#pragma once

#include <cmath>
#include <string>
#include <vector>

namespace Science
{
    // 解析解・保存則・文献値との比較 1 件。数値誤差と物理モデルの誤差を区別できるよう、比較相手（Reference）を残す。
    struct ValidationCheck
    {
        std::string Name;
        double Measured = 0.0;
        double Expected = 0.0;
        double Tolerance = 0.0; // 許容する絶対誤差
        std::string Unit;
        std::string Reference;

        double Error() const
        {
            return Measured - Expected;
        }
        bool Passed() const
        {
            return std::isfinite(Measured) && std::fabs(Error()) <= Tolerance;
        }
    };

    using ValidationReport = std::vector<ValidationCheck>;

    inline bool AllPassed(const ValidationReport& report)
    {
        for (const ValidationCheck& check : report)
        {
            if (!check.Passed())
            {
                return false;
            }
        }
        return !report.empty();
    }
}
