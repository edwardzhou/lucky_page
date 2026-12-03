// 主机侧 Unity 垫片：只提供 lucky_test.h 用到的宏，够跑纯逻辑单测即可（不是真 Unity）。
// 用法见 test_apps/host_test.ps1（-include 强制先包含；守卫名与真 Unity 相同 → 真 unity.h 被跳过）。
// 断言语义同片上 Unity：失败即中止（exit 1）。
#ifndef _UNITY_H_
#define _UNITY_H_
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

typedef int UNITY_INT;

inline void UnityFail(const char* file, int line, const std::string& msg) {
    std::fprintf(stderr, "FAIL %s:%d %s\n", file, line, msg.c_str());
    std::exit(1);
}
#define UFAIL(msg) UnityFail(__FILE__, __LINE__, (msg))

#define TEST_ASSERT_EQUAL(expected, actual)                                                   \
    do {                                                                                      \
        UNITY_INT e_ = (UNITY_INT)(expected), a_ = (UNITY_INT)(actual);                      \
        if (e_ != a_) UFAIL("expected " + std::to_string(e_) + " was " + std::to_string(a_)); \
    } while (0)
#define TEST_ASSERT_EQUAL_STRING(expected, actual)                                                     \
    do { if (std::strcmp((expected), (actual)) != 0)                                                   \
             UFAIL(std::string("expected '") + (expected) + "' was '" + (actual) + "'"); } while (0)
#define TEST_ASSERT_NOT_EQUAL(expected, actual)                                                       \
    do { if ((UNITY_INT)(expected) == (UNITY_INT)(actual)) UFAIL("expected not equal"); } while (0)
#define TEST_ASSERT_LESS_THAN(threshold, actual)                                                      \
    do { if (!((UNITY_INT)(actual) < (UNITY_INT)(threshold))) UFAIL("expected less than"); } while (0)
#define TEST_ASSERT_LESS_OR_EQUAL(threshold, actual)                                                  \
    do { if (!((UNITY_INT)(actual) <= (UNITY_INT)(threshold))) UFAIL("expected <="); } while (0)
#define TEST_ASSERT_GREATER_THAN(threshold, actual)                                                   \
    do { if (!((UNITY_INT)(actual) > (UNITY_INT)(threshold))) UFAIL("expected >"); } while (0)
#define TEST_ASSERT_GREATER_OR_EQUAL(threshold, actual)                                               \
    do { if (!((UNITY_INT)(actual) >= (UNITY_INT)(threshold))) UFAIL("expected >="); } while (0)
#define TEST_ASSERT_TRUE(c)  do { if (!(c)) UFAIL("expected true"); } while (0)
#define TEST_ASSERT_FALSE(c) do { if (c) UFAIL("expected false"); } while (0)
#define TEST_ASSERT_DOUBLE_WITHIN(delta, expected, actual)                                            \
    do { if (std::fabs((double)(actual) - (double)(expected)) > (double)(delta)) UFAIL("not within"); } while (0)
#define TEST_ASSERT_EQUAL_DOUBLE(expected, actual)                                                    \
    do { if ((double)(actual) != (double)(expected)) UFAIL("expected equal double"); } while (0)

// TEST_CASE("Group.Name", "[tags]") → 自注册进全局表；main() 逐个运行，打印 RUN/PASS
// （lucky_test.h 把 TEST(Group, Name) 桥接成 TEST_CASE，这里只需提供 TEST_CASE）
struct HostTest { void (*fn)(); const char* name; };
inline std::vector<HostTest>& HostTests() { static std::vector<HostTest> v; return v; }
struct HostTestReg {
    HostTestReg(void (*fn)(), const char* name) { HostTests().push_back({fn, name}); }
};
#define LUCKY_CAT2(a, b) a##b
#define LUCKY_CAT(a, b) LUCKY_CAT2(a, b)   // 间接拼接：让 __LINE__ 先展开
#define TEST_CASE(name, tags)                                                           \
    static void LUCKY_CAT(lucky_body_, __LINE__)(void);                                 \
    static HostTestReg LUCKY_CAT(lucky_reg_, __LINE__)(&LUCKY_CAT(lucky_body_, __LINE__), (name)); \
    static void LUCKY_CAT(lucky_body_, __LINE__)(void)

inline int LuckyHostTestMain() {
    for (const HostTest& t : HostTests()) {
        std::printf("RUN   %s\n", t.name);
        t.fn();
        std::printf("PASS  %s\n", t.name);
    }
    std::printf("%d tests, 0 failed\n", (int)HostTests().size());
    return 0;
}

#endif  // _UNITY_H_
