// test_dns_response.cc — 捕获门户 DNS 应答构造（纯逻辑）
//（设计 specs/2026-11-28-net-load-tuning.md，用例移植自 esp32-dmx-relay 的 test/dns_response_test.cc）
//
// 为什么要有它：手机连上热点后靠 DNS 把"连通性探测域名"解析到设备，才会弹配网页。
// 旧实现在查询报文尾部就地追加答案，不判 QR/QDCOUNT/QCLASS/压缩指针 —— 畸形查询可能越界或答非所问。
//
// 覆盖：A 查询（带/不带 EDNS0）/ AAAA 空答案 / 非法输入拒绝 / 长域名不越界
#include "lucky_test.h"

#include <cstring>
#include <vector>

#include "wifi/dns_response.h"

namespace {

// 构造查询报文：header + QNAME + QTYPE/QCLASS，可选追加 EDNS0 OPT 附加记录
std::vector<uint8_t> MakeQuery(const char* name, uint16_t qtype, bool edns) {
    std::vector<uint8_t> query(12, 0);
    query[0] = 0xAB;
    query[1] = 0xCD;           // ID
    query[2] = 0x01;           // RD
    query[3] = 0x20;           // AD
    query[5] = 1;              // QDCOUNT = 1
    query[11] = edns ? 1 : 0;  // ARCOUNT

    const char* label = name;
    while (*label != '\0') {
        const char* dot = std::strchr(label, '.');
        const size_t len = dot != nullptr ? static_cast<size_t>(dot - label) : std::strlen(label);
        query.push_back(static_cast<uint8_t>(len));
        query.insert(query.end(), label, label + len);
        if (dot == nullptr) {
            break;
        }
        label = dot + 1;
    }
    query.push_back(0);  // QNAME 结束
    query.push_back(static_cast<uint8_t>(qtype >> 8));
    query.push_back(static_cast<uint8_t>(qtype & 0xFF));
    query.push_back(0x00);
    query.push_back(0x01);  // QCLASS = IN

    if (edns) {
        // OPT：根域名 + TYPE=41 + CLASS=4096(UDP 载荷) + TTL=0 + RDLENGTH=0
        const uint8_t opt[] = {0x00, 0x00, 0x29, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        query.insert(query.end(), opt, opt + sizeof(opt));
    }
    return query;
}

// 问题段长度（含结尾 0 与 QTYPE/QCLASS）
int QuestionLength(const std::vector<uint8_t>& query) {
    int end = 12;
    while (end < static_cast<int>(query.size()) && query[end] != 0) {
        end += query[end] + 1;
    }
    return end + 5 - 12;
}

const uint8_t kGateway[4] = {192, 168, 4, 1};

int Build(const std::vector<uint8_t>& query, std::vector<uint8_t>* reply) {
    return BuildDnsResponse(query.data(), static_cast<int>(query.size()), reply->data(),
                            static_cast<int>(reply->size()), kGateway);
}

}  // namespace

// A 查询 + EDNS0：应答 = 头 + 问题段 + 1 条 A 记录；OPT 必须被丢掉（ARCOUNT=0）
TEST(DnsResponse, AQueryWithEdns) {
    const auto query = MakeQuery("connectivitycheck.gstatic.com", 1, true);
    const int question_len = QuestionLength(query);

    std::vector<uint8_t> reply(512, 0xEE);
    const int len = Build(query, &reply);

    EXPECT_EQ(len, 12 + question_len + 16);
    EXPECT_EQ(reply[0], 0xAB);
    EXPECT_EQ(reply[1], 0xCD);      // ID 回填
    EXPECT_TRUE((reply[2] & 0x80) != 0);  // QR
    EXPECT_TRUE((reply[2] & 0x04) != 0);  // AA
    EXPECT_TRUE((reply[2] & 0x01) != 0);  // RD 沿用
    EXPECT_EQ(reply[3], 0x80);      // RA + RCODE=NOERROR
    EXPECT_EQ(reply[5], 1);         // QDCOUNT
    EXPECT_EQ(reply[7], 1);         // ANCOUNT
    EXPECT_EQ(reply[11], 0);        // ARCOUNT：OPT 已丢弃
    EXPECT_EQ(0, std::memcmp(reply.data() + 12, query.data() + 12, question_len));

    const uint8_t* answer = reply.data() + 12 + question_len;
    EXPECT_EQ(answer[0], 0xC0);
    EXPECT_EQ(answer[1], 0x0C);  // 名称指针 → 问题里的域名
    EXPECT_EQ(answer[3], 0x01);  // TYPE=A
    EXPECT_EQ(answer[5], 0x01);  // CLASS=IN
    EXPECT_EQ(answer[8], 0x00);
    EXPECT_EQ(answer[9], 60);    // TTL = 60s
    EXPECT_EQ(answer[11], 0x04); // RDLENGTH
    EXPECT_EQ(0, std::memcmp(answer + 12, kGateway, 4));
}

TEST(DnsResponse, AQueryWithoutEdns) {
    const auto query = MakeQuery("captive.apple.com", 1, false);
    const int question_len = QuestionLength(query);

    std::vector<uint8_t> reply(512, 0);
    const int len = Build(query, &reply);

    EXPECT_EQ(len, 12 + question_len + 16);
    EXPECT_EQ(reply[7], 1);
    EXPECT_EQ(0, std::memcmp(reply.data() + 12 + question_len + 12, kGateway, 4));
}

// AAAA 不答地址，但必须是 NOERROR 空答案，客户端才会回落到 A 查询；且不写多余字节
TEST(DnsResponse, AaaaQueryGetsEmptyAnswer) {
    const auto query = MakeQuery("www.msftconnecttest.com", 28, true);
    const int question_len = QuestionLength(query);

    std::vector<uint8_t> reply(512, 0xEE);
    const int len = Build(query, &reply);

    EXPECT_EQ(len, 12 + question_len);
    EXPECT_EQ(reply[3], 0x80);                  // RCODE=NOERROR
    EXPECT_EQ(reply[7], 0);                     // ANCOUNT = 0
    EXPECT_EQ(reply[11], 0);                    // ARCOUNT = 0
    EXPECT_EQ(reply[12 + question_len], 0xEE);  // 没写多余字节
}

TEST(DnsResponse, RejectsInvalidQueries) {
    std::vector<uint8_t> reply(512, 0);

    // 1) 应答报文（QR=1）不处理
    auto response = MakeQuery("a.example", 1, false);
    response[2] |= 0x80;
    EXPECT_EQ(Build(response, &reply), 0);

    // 2) 多问题不处理
    auto multi = MakeQuery("a.example", 1, false);
    multi[5] = 2;
    EXPECT_EQ(Build(multi, &reply), 0);

    // 3) 压缩指针出现在问题名里：畸形报文
    auto compressed = MakeQuery("a.example", 1, false);
    compressed[12] = 0xC0;
    EXPECT_EQ(Build(compressed, &reply), 0);

    // 4) QCLASS 不是 IN：不答
    auto ch = MakeQuery("a.example", 1, false);
    ch[ch.size() - 1] = 3;   // QCLASS=CH
    EXPECT_EQ(Build(ch, &reply), 0);

    // 5) 截断报文（丢掉 QTYPE/QCLASS）
    auto truncated = MakeQuery("a.example", 1, false);
    truncated.resize(truncated.size() - 3);
    EXPECT_EQ(Build(truncated, &reply), 0);

    // 6) 小于 DNS 头
    EXPECT_EQ(BuildDnsResponse(truncated.data(), 5, reply.data(), static_cast<int>(reply.size()),
                               kGateway),
              0);

    // 7) 应答缓冲放不下
    auto query = MakeQuery("a.example", 1, false);
    std::vector<uint8_t> small(20, 0);
    EXPECT_EQ(BuildDnsResponse(query.data(), static_cast<int>(query.size()), small.data(),
                               static_cast<int>(small.size()), kGateway),
              0);

    // 8) 空指针
    EXPECT_EQ(BuildDnsResponse(nullptr, 0, reply.data(), static_cast<int>(reply.size()), kGateway), 0);
    EXPECT_EQ(BuildDnsResponse(query.data(), static_cast<int>(query.size()), nullptr, 512, kGateway), 0);
}

// 长域名 + EDNS0：应答不能越界，也不能把 OPT 当成答案
TEST(DnsResponse, LongNameStillFits) {
    char name[256] = {0};
    for (int i = 0; i < 4; ++i) {
        std::strcat(name, "abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz.");
    }
    name[std::strlen(name) - 1] = '\0';
    const auto query = MakeQuery(name, 1, true);

    std::vector<uint8_t> reply(512, 0xEE);
    const int len = Build(query, &reply);

    EXPECT_GT(len, 0);
    EXPECT_LE(len, 512);
    EXPECT_EQ(reply[7], 1);
    EXPECT_EQ(reply[11], 0);
    EXPECT_EQ(0, std::memcmp(reply.data() + len - 4, kGateway, 4));
}
