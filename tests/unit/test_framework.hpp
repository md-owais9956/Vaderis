#pragma once

// Minimal dependency-free unit test harness.
//
//   TEST(name) { CHECK(cond); CHECK_EQ(actual, expected); }
//
// A failed check throws, aborting only the current test. test_main.cpp runs
// every registered test and returns a non-zero exit code if any failed.

#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace vaderis::testing {

struct TestCase {
    const char* name;
    void (*function)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const char* name, void (*function)()) { registry().push_back({name, function}); }
};

class CheckFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

template <typename T, typename = void>
struct IsStreamable : std::false_type {};
template <typename T>
struct IsStreamable<T, std::void_t<decltype(std::declval<std::ostream&>() << std::declval<const T&>())>>
    : std::true_type {};

template <typename T, typename = void>
struct IsRange : std::false_type {};
template <typename T>
struct IsRange<T, std::void_t<decltype(std::declval<const T&>().begin()), decltype(std::declval<const T&>().end())>>
    : std::true_type {};

template <typename T>
std::string describe(const T& value) {
    std::ostringstream out;
    if constexpr (std::is_convertible_v<T, std::string>) {
        // Make control characters visible so RESP strings are readable.
        out << '"';
        for (const char c : std::string(value)) {
            if (c == '\r') out << "\\r";
            else if (c == '\n') out << "\\n";
            else out << c;
        }
        out << '"';
    } else if constexpr (IsRange<T>::value) {
        out << '[';
        bool first = true;
        for (const auto& element : value) {
            out << (first ? "" : ", ") << describe(element);
            first = false;
        }
        out << ']';
    } else if constexpr (IsStreamable<T>::value) {
        out << value;
    } else {
        out << "<unprintable>";
    }
    return out.str();
}

} // namespace vaderis::testing

#define VADERIS_CONCAT_INNER(a, b) a##b
#define VADERIS_CONCAT(a, b) VADERIS_CONCAT_INNER(a, b)

#define TEST(name)                                                                        \
    static void name();                                                                   \
    static const ::vaderis::testing::Registrar VADERIS_CONCAT(registrar_, name)(#name, name); \
    static void name()

#define CHECK(condition)                                                                              \
    do {                                                                                              \
        if (!(condition)) {                                                                           \
            throw ::vaderis::testing::CheckFailure(std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
                                                   ": CHECK(" #condition ") failed");                 \
        }                                                                                             \
    } while (false)

#define CHECK_EQ(actual, expected)                                                                     \
    do {                                                                                               \
        const auto vaderisActual = (actual);                                                           \
        const auto vaderisExpected = (expected);                                                       \
        if (!(vaderisActual == vaderisExpected)) {                                                     \
            throw ::vaderis::testing::CheckFailure(                                                    \
                std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": CHECK_EQ(" #actual ", " #expected \
                ") failed\n      actual:   " + ::vaderis::testing::describe(vaderisActual) +          \
                "\n      expected: " + ::vaderis::testing::describe(vaderisExpected));                 \
        }                                                                                              \
    } while (false)

#define CHECK_THROWS(statement, ExceptionType)                                                         \
    do {                                                                                               \
        bool vaderisThrew = false;                                                                     \
        try {                                                                                          \
            statement;                                                                                 \
        } catch (const ExceptionType&) {                                                               \
            vaderisThrew = true;                                                                       \
        }                                                                                              \
        if (!vaderisThrew) {                                                                           \
            throw ::vaderis::testing::CheckFailure(std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
                                                   ": expected " #ExceptionType " from: " #statement); \
        }                                                                                              \
    } while (false)
