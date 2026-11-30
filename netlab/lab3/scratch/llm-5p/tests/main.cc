/* SPDX-License-Identifier: GPL-2.0-only */
#include <gtest/gtest.h>

#include <iostream>
#include <map>
#include <string>
#include <string_view>

namespace
{
constexpr int TOTAL_CHECKPOINTS = 22;

/**
 * Identify a graded checkpoint suite.
 * @param name GoogleTest suite name.
 * @return Whether the name is CP01 through CP22.
 */
bool
IsCheckpoint(std::string_view name)
{
    if (name.size() != 4 || name.substr(0, 2) != "CP" || name[2] < '0' || name[2] > '9' ||
        name[3] < '0' || name[3] > '9')
    {
        return false;
    }
    int number = (name[2] - '0') * 10 + name[3] - '0';
    return number >= 1 && number <= TOTAL_CHECKPOINTS;
}

/** Report checkpoint results for the selected GoogleTest suites. */
class CheckpointResults : public testing::EmptyTestEventListener
{
  public:
    void OnTestIterationEnd(const testing::UnitTest& tests, int) override
    {
        for (int i = 0; i < tests.total_test_suite_count(); ++i)
        {
            const auto* suite = tests.GetTestSuite(i);
            if (!IsCheckpoint(suite->name()) || suite->test_to_run_count() == 0)
            {
                continue;
            }
            auto& result = m_results[suite->name()];
            result.selected = suite->test_to_run_count();
            result.total = suite->total_test_count();
            result.passed &= suite->ad_hoc_test_result().Passed();
            result.passed &= tests.ad_hoc_test_result().Passed();
            for (int j = 0; j < suite->total_test_count(); ++j)
            {
                const auto* test = suite->GetTestInfo(j);
                result.passed &= test->should_run() && test->result()->Passed() &&
                                 !test->result()->Skipped();
            }
        }
    }

    void OnTestProgramEnd(const testing::UnitTest&) override
    {
        int passed = 0;
        for (const auto& [name, result] : m_results)
        {
            const char* status = result.passed ? "PASS" : "FAIL";
            if (result.selected != result.total)
            {
                status = "INCOMPLETE";
            }
            passed += result.passed;
            std::cout << "[ CHECKPOINT ] " << name << ": " << status << " (" << result.selected
                      << "/" << result.total << " cases selected)\n";
        }
        std::cout << "[ CHECKPOINT ] " << passed << "/" << m_results.size()
                  << " checkpoints passed" << std::endl;
    }

  private:
    /** Accumulate results across repeated test iterations. */
    struct Result
    {
        int selected{0};   ///< Cases selected by the filter.
        int total{0};      ///< Cases registered in this checkpoint.
        bool passed{true}; ///< Whether all cases passed in every iteration.
    };

    std::map<std::string, Result> m_results; ///< Results indexed by checkpoint name.
};
} // namespace

int
main(int argc, char* argv[])
{
    testing::InitGoogleTest(&argc, argv);
    testing::UnitTest::GetInstance()->listeners().Append(new CheckpointResults);
    return RUN_ALL_TESTS();
}
