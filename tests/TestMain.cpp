// Usage: emugbds_tests [suite or part of a test's name ...]   (nothing: every test)
//        emugbds_tests --emit-fixtures <folder>               (ROMs for the command-line and UI tests)

#include "TestSupport.h"

namespace emugbds::tests {
namespace {

struct Suite {
    std::string_view name;
    std::vector<NamedTest> tests;
};

int Run(const std::vector<std::string_view>& wanted) {
    const std::vector<Suite> suites = {
        {"arm", ArmTests()},
        {"gb-cpu", GbCpuTests()},
        {"gb", GbTests()},
        {"gba-cpu", GbaCpuTests()},
        {"gba", GbaTests()},
        {"gba-video", GbaVideoTests()},
        {"ds", DsTests()},
        {"dsi", DsiTests()},
        {"ds-video", DsVideoTests()},
        {"ds-devices", DsDevicesTests()},
        {"runtime", RuntimeTests()},
        {"frontend", FrontendTests()},
    };
    int run = 0;
    int failures = 0;
    for (const Suite& suite : suites) {
        for (const NamedTest& test : suite.tests) {
            const bool chosen = wanted.empty() || std::any_of(wanted.begin(), wanted.end(), [&](std::string_view want) {
                const bool names_suite = std::any_of(suites.begin(), suites.end(), [&](const Suite& any) { return any.name == want; });
                return names_suite ? want == suite.name : std::string_view(test.name).find(want) != std::string_view::npos;
            });
            if (!chosen) {
                continue;
            }
            std::cout << "[TEST] " << test.name << "\n";
            TestContext context;
            test.fn(context);
            std::cout << (context.failures == 0 ? "  PASS" : "  FAIL (" + std::to_string(context.failures) + ")") << "\n";
            failures += context.failures;
            ++run;
        }
    }
    if (run == 0) {
        std::cerr << "No test matches.\n";
        return 1;
    }
    if (failures != 0) {
        std::cerr << "Test failures: " << failures << "\n";
        return 1;
    }
    std::cout << "All " << run << " tests passed.\n";
    return 0;
}

} // namespace
} // namespace emugbds::tests

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--emit-fixtures") {
        emugbds::tests::EmitFixtures(std::filesystem::path(argv[2]));
        std::cout << "Wrote fixtures to " << argv[2] << "\n";
        return 0;
    }
    const int result = emugbds::tests::Run({argv + 1, argv + argc});
    std::error_code error;
    std::filesystem::remove_all(emugbds::tests::MakeTempRoot(), error);
    return result;
}
