// Runs the registered tests: all of them, or those whose name contains argv[1]. MIT License.
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "test.hpp"

namespace test {
namespace {

struct Case {
    const char* name;
    Fn          fn;
};

constexpr int kMaxCases = 512;
Case cases[kMaxCases];
int  case_count = 0;
int  current_failures = 0;

}  // namespace

Registrar::Registrar(const char* name, Fn fn)
{
    if (case_count < kMaxCases) cases[case_count++] = Case{name, fn};
}

void fail(const char* file, int line, const char* expression)
{
    std::printf("  %s:%d: CHECK(%s)\n", file, line, expression);
    ++current_failures;
}

static void print_number(Number n)
{
    if (n.is_signed)
        std::printf("%lld", static_cast<long long>(n.bits));
    else
        std::printf("%llu (0x%llx)", n.bits, n.bits);
}

void fail_eq(const char* file, int line, const char* a, const char* b, Number va, Number vb)
{
    std::printf("  %s:%d: CHECK_EQ(%s, %s): ", file, line, a, b);
    print_number(va);
    std::printf(" != ");
    print_number(vb);
    std::printf("\n");
    ++current_failures;
}

bool same_bytes(const void* a, const void* b, size_t length) { return std::memcmp(a, b, length) == 0; }

bool on_ci()
{
#ifdef _MSC_VER
    char* value = nullptr;
    size_t size = 0;
    const bool set = _dupenv_s(&value, &size, "CI") == 0 && value != nullptr;
    std::free(value);
    return set;
#else
    return std::getenv("CI") != nullptr;
#endif
}

void fail_bytes(const char* file, int line, const char* a, const char* b, const void* va, const void* vb,
                size_t length)
{
    std::printf("  %s:%d: CHECK_BYTES(%s, %s)\n", file, line, a, b);
    const auto* pa = static_cast<const unsigned char*>(va);
    const auto* pb = static_cast<const unsigned char*>(vb);
    for (size_t i = 0; i < length; ++i) {
        if (pa[i] != pb[i]) std::printf("    byte %zu: %02x != %02x\n", i, pa[i], pb[i]);
    }
    ++current_failures;
}

}  // namespace test

int main(int argc, char** argv)
{
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    int failed = 0;
    for (int i = 0; i < test::case_count; ++i) {
        const test::Case& c = test::cases[i];
        if (filter && !std::strstr(c.name, filter)) continue;
        test::current_failures = 0;
        c.fn();
        ++run;
        if (test::current_failures) {
            ++failed;
            std::printf("[FAIL] %s\n", c.name);
        } else {
            std::printf("[ ok ] %s\n", c.name);
        }
    }
    std::printf("%d tests, %d failed\n", run, failed);
    return failed || run == 0 ? 1 : 0;
}
