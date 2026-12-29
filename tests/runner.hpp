#pragma once

// Minimal dependency-free C++23 runner: registers cases per suite
// via VORK_TEST("suite/name") and allows prefix filtering with argv[1].

#include <atomic>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace vork::tests {

struct TestCase {
    std::string name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline std::atomic<int>& checks() {
    static std::atomic<int> total{0};
    return total;
}

inline std::atomic<int>& failures() {
    static std::atomic<int> total{0};
    return total;
}

inline std::string& currentCase() {
    static std::string name;
    return name;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back({name, fn});
    }
};

struct RequirementFailed : std::exception {};

inline void fail(const char* expr, const char* file, int line, bool critical) {
    ++failures();
    std::cerr << "  [FAIL] " << currentCase() << " :: " << file << ":" << line
              << " -> " << expr << "\n";
    if (critical) throw RequirementFailed{};
}

inline int run(int argc, char* argv[]) {
    const std::string filter = (argc > 1) ? argv[1] : "all";
    int executed = 0;
    const int initial_failures = failures();

    for (const auto& test_case : registry()) {
        if (filter != "all" && test_case.name != filter &&
            !test_case.name.starts_with(filter + "/")) {
            continue;
        }
        ++executed;
        currentCase() = test_case.name;
        const int case_failures = failures();
        try {
            test_case.fn();
        } catch (const RequirementFailed&) {
            // REQUIRE already recorded the failure: abort only this case.
        } catch (const std::exception& e) {
            ++failures();
            std::cerr << "  [FAIL] " << test_case.name << " :: unexpected exception: " << e.what() << "\n";
        } catch (...) {
            ++failures();
            std::cerr << "  [FAIL] " << test_case.name << " :: unknown exception\n";
        }
        if (failures() == case_failures) {
            std::cout << "  [ OK ] " << test_case.name << "\n";
        }
    }

    const int new_failures = failures() - initial_failures;
    if (executed == 0) {
        std::cerr << "[CTEST] No cases for filter '" << filter << "'\n";
        return 1;
    }
    std::cout << "[CTEST] filter='" << filter << "' cases=" << executed
              << " checks=" << checks() << " failures=" << new_failures << "\n";
    return new_failures == 0 ? 0 : 1;
}

} // namespace vork::tests

#define VORK_CONCAT_IMPL(a, b) a##b
#define VORK_CONCAT(a, b) VORK_CONCAT_IMPL(a, b)

#define VORK_TEST(name)                                                         \
    static void VORK_CONCAT(vork_case_, __LINE__)();                            \
    static ::vork::tests::Registrar VORK_CONCAT(vork_reg_, __LINE__)(           \
        name, &VORK_CONCAT(vork_case_, __LINE__));                              \
    static void VORK_CONCAT(vork_case_, __LINE__)()

#define CHECK(expr)                                                             \
    do {                                                                        \
        ++::vork::tests::checks();                                              \
        if (!(expr)) ::vork::tests::fail(#expr, __FILE__, __LINE__, false);     \
    } while (false)

#define REQUIRE(expr)                                                           \
    do {                                                                        \
        ++::vork::tests::checks();                                              \
        if (!(expr)) ::vork::tests::fail(#expr, __FILE__, __LINE__, true);      \
    } while (false)
