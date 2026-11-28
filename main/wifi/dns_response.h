#ifndef _DNS_RESPONSE_H_
#define _DNS_RESPONSE_H_

#include <cstdint>
#include <cstring>

// 捕获门户 DNS 应答构造（纯函数，可上单测宿主：test_apps/main/test_dns_response.cc）。
//
// 能力移植自 esp32-dmx-relay 的 wifi/dns_response.h（2026-11-28，网络负载配置优化）。
//
// 规则：
//   - 只处理「单问题的标准查询」；应答报文（QR=1）、多问题、QNAME 里出现压缩指针、报文残缺，一律不应答；
//   - A 查询回答 gateway 的 IPv4；其它类型（AAAA 等）回 NOERROR + 0 答案，让客户端回落到 A；
//   - 应答写**独立缓冲**并做容量检查，杜绝旧实现"在查询报文尾部就地追加"的越界风险；
//   - 显式重写 QDCOUNT/ANCOUNT/NSCOUNT，强制 ARCOUNT=0 丢弃 EDNS0 OPT（旧实现靠截断长度"碰巧"丢掉）。
//
// 返回应答字节数，0 表示不应答。
inline int BuildDnsResponse(const uint8_t* query, int query_len, uint8_t* reply, int reply_capacity,
                            const uint8_t gateway[4]) {
    constexpr int kHeaderLength = 12;
    constexpr int kAnswerLength = 16;  // 名称指针 2 + 类型 2 + 类 2 + TTL 4 + 数据长度 2 + IPv4 4
    constexpr uint32_t kAnswerTtlSeconds = 60;

    if (query == nullptr || reply == nullptr || query_len < kHeaderLength ||
        reply_capacity < kHeaderLength) {
        return 0;
    }

    const uint16_t flags = static_cast<uint16_t>((query[2] << 8) | query[3]);
    const uint16_t question_count = static_cast<uint16_t>((query[4] << 8) | query[5]);
    if ((flags & 0x8000) != 0 || question_count != 1) {
        return 0;  // 不是查询，或问题数不是 1：不处理
    }

    // 跳过 QNAME：长度前缀标签 + 结尾 0；查询里不应出现压缩指针（高两位为 11 即畸形）
    int pos = kHeaderLength;
    while (pos < query_len && query[pos] != 0) {
        if ((query[pos] & 0xC0) != 0) {
            return 0;
        }
        pos += query[pos] + 1;
    }
    if (pos + 5 > query_len) {
        return 0;  // QTYPE/QCLASS 被截断
    }
    const int question_len = pos + 5 - kHeaderLength;
    const uint16_t qtype = static_cast<uint16_t>((query[pos + 1] << 8) | query[pos + 2]);
    const uint16_t qclass = static_cast<uint16_t>((query[pos + 3] << 8) | query[pos + 4]);
    if (qclass != 1) {
        return 0;  // 只认 IN（旧实现不判：任何类别都答一条 IN 的 A 记录）
    }

    const bool want_a = (qtype == 1);
    const int reply_len = kHeaderLength + question_len + (want_a ? kAnswerLength : 0);
    if (reply_len > reply_capacity) {
        return 0;
    }

    std::memcpy(reply, query, kHeaderLength);
    reply[2] = static_cast<uint8_t>(0x80 | 0x04 | (query[2] & 0x01));  // QR + AA + 沿用 RD
    reply[3] = 0x80;                                                   // RA，RCODE=NOERROR
    reply[4] = 0x00;
    reply[5] = 0x01;  // QDCOUNT
    reply[6] = 0x00;
    reply[7] = want_a ? 0x01 : 0x00;  // ANCOUNT
    reply[8] = 0x00;
    reply[9] = 0x00;  // NSCOUNT
    reply[10] = 0x00;
    reply[11] = 0x00;  // ARCOUNT：丢弃 EDNS0 OPT

    std::memcpy(reply + kHeaderLength, query + kHeaderLength, question_len);

    if (want_a) {
        uint8_t* answer = reply + kHeaderLength + question_len;
        answer[0] = 0xC0;
        answer[1] = 0x0C;  // 名称指针，指向问题里的域名
        answer[2] = 0x00;
        answer[3] = 0x01;  // TYPE=A
        answer[4] = 0x00;
        answer[5] = 0x01;  // CLASS=IN
        answer[6] = 0x00;
        answer[7] = 0x00;
        answer[8] = static_cast<uint8_t>((kAnswerTtlSeconds >> 8) & 0xFF);
        answer[9] = static_cast<uint8_t>(kAnswerTtlSeconds & 0xFF);  // TTL = 60s
        answer[10] = 0x00;
        answer[11] = 0x04;  // RDLENGTH
        std::memcpy(answer + 12, gateway, 4);  // 网络序原样拷贝
    }

    return reply_len;
}

#endif  // _DNS_RESPONSE_H_
