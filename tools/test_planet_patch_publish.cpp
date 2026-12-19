// Models the engine publication transaction; does not execute graphics or ECS.
#include "rendering/field/planetpatchpublish.h"
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <set>

int main()
{
    using namespace UnifiedField::PlanetPatchPublish;
    int active = 1, uploadCalls = 0, failures = 0;
    bool current = true, canRetire = true, upload = true, commit = true;
    std::set<int> alive{1}, retired;
    const auto check = [](bool ok) { if (!ok) std::abort(); };
    const auto replace = [&] {
        return Replace(active, [&] { return current; }, [&](int) { return canRetire; },
            [&]() -> std::optional<int> {
                const auto staged = 2 + uploadCalls++;
                alive.insert(staged);
                if (!upload)
                {
                    ++failures;
                    alive.erase(staged); // RAII rollback of partially uploaded ECS.
                    return {};
                }
                return staged;
            }, [&] { return commit; },
            [&](int previous) { check(previous != active && alive.count(active)); retired.insert(previous); alive.erase(previous); },
            [&](int staged) { alive.erase(staged); });
    };
    current = false;
    check(replace() == Status::Stale && uploadCalls == 0 && active == 1);
    current = true;
    canRetire = false;
    check(replace() == Status::Retry && uploadCalls == 0 && active == 1 && retired.empty());
    canRetire = true;
    upload = false;
    check(replace() == Status::UploadFailed && failures == 1 && active == 1 && alive.size() == 1 && retired.empty());
    upload = true;
    commit = false;
    check(replace() == Status::Stale && active == 1 && alive.size() == 1 && retired.empty());
    commit = true;
    check(replace() == Status::Published && active == 4 && alive.size() == 1 && retired.count(1));
    check(replace() == Status::Published && active == 5 && alive.size() == 1 && retired.count(4));
    std::puts("Planet GPU/ECS publication transaction passed (test double).");
}
