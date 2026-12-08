// A minimal test harness for the ds5e protocol tests. MIT License.
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace test {

using Fn = void (*)();

struct Registrar {
    Registrar(const char* name, Fn fn);
};

struct Number {
    unsigned long long bits;
    bool               is_signed;
};

template <typename T>
Number number(const T& v)
{
    if constexpr (std::is_enum_v<T>) {
        return number(static_cast<std::underlying_type_t<T>>(v));
    } else if constexpr (std::is_same_v<T, bool>) {
        return {v ? 1ull : 0ull, false};
    } else if constexpr (std::is_signed_v<T>) {
        return {static_cast<unsigned long long>(static_cast<long long>(v)), true};
    } else {
        return {static_cast<unsigned long long>(v), false};
    }
}

void fail(const char* file, int line, const char* expression);
void fail_eq(const char* file, int line, const char* a, const char* b, Number va, Number vb);
void fail_bytes(const char* file, int line, const char* a, const char* b, const void* va, const void* vb,
                size_t length);
bool same_bytes(const void* a, const void* b, size_t length);

// True on a CI runner (the CI environment variable is set). A shared runner delays a thread by
// tens of milliseconds now and then, so timing bounds loosen there; structural checks do not.
bool on_ci();

}  // namespace test

#define TEST_CONCAT_(a, b) a##b
#define TEST_CONCAT(a, b) TEST_CONCAT_(a, b)

#define TEST(name)                                                                    \
    static void name();                                                               \
    static const ::test::Registrar TEST_CONCAT(registrar_, name)(#name, &name);       \
    static void name()

#define CHECK(expression)                                                             \
    do {                                                                              \
        if (!(expression)) ::test::fail(__FILE__, __LINE__, #expression);             \
    } while (0)

// Copies its operands: a reference to a member of a packed wire struct may be misaligned.
#define CHECK_EQ(a, b)                                                                \
    do {                                                                              \
        const auto test_a_ = (a);                                                     \
        const auto test_b_ = (b);                                                     \
        if (!(test_a_ == test_b_))                                                    \
            ::test::fail_eq(__FILE__, __LINE__, #a, #b, ::test::number(test_a_),       \
                            ::test::number(test_b_));                                 \
    } while (0)

#define CHECK_BYTES(a, b, length)                                                     \
    do {                                                                              \
        if (!::test::same_bytes((a), (b), (length)))                                  \
            ::test::fail_bytes(__FILE__, __LINE__, #a, #b, (a), (b), (length));       \
    } while (0)
