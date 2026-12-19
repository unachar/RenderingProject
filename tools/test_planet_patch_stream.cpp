#include "rendering/field/planetpatchstream.h"

#include <cstdio>
#include <cstdlib>
#include <future>
#include <limits>
#include <optional>
#include <utility>

namespace F = UnifiedField;
namespace P = F::PlanetField;
namespace G = F::PlanetPatch;
namespace S = F::PlanetPatchStream;
static unsigned checks;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "planet_patch_stream: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

static P::Elevation Flat(F::Vec3, std::uint32_t)
{
    return {};
}

static S::Request Request()
{
    S::Request r;
    r.planet = {10.0, 0.0, 27u, 0u};
    r.patch.cellsPerAxis = 4;
    r.chunks = {{2, -1, 0}, {2, 0, 0}, {4, 0, 0}, {0, 0, 0}};
    return r;
}

int main()
{
    S::Coordinator stream;
    const auto owner = stream.OpenOwner();
    auto request = Request();
    CHECK(stream.Submit(owner, 1, request) == S::SubmitStatus::Queued);
    request.chunks.clear(); // Worker must get the submitted snapshot, not a borrowed vector.
    auto first = stream.TakeWork();
    CHECK(first.has_value() && !stream.TakeWork() && !stream.Displayed() && !stream.Ready());
    auto job = std::async(std::launch::async, [work = std::move(*first)]() mutable
    {
        return S::Bake(std::move(work), Flat);
    });
    CHECK(stream.Finish(S::Bake(std::move(*first), Flat)) == S::FinishStatus::Unexpected);
    auto baked = job.get();
    CHECK((baked.Id() == S::Token{owner, 1} && baked.Result() && baked.Result()->patches.size() == 4));
    CHECK(stream.Finish(std::move(baked)) == S::FinishStatus::Ready);
    CHECK(!baked.Result() && stream.Finish(std::move(baked)) == S::FinishStatus::Unexpected);
    const auto* ready = stream.Ready();
    CHECK(ready && !stream.Displayed()); // CPU-ready is not yet an engine publication.
    CHECK(ready->patches.size() == 4);
    CHECK(!ready->patches[0].result.mesh.indices.empty() && !ready->patches[1].result.mesh.indices.empty());
    CHECK(ready->patches[2].status == G::Status::CulledOutside && ready->patches[2].result.mesh.indices.empty());
    CHECK(ready->patches[3].status == G::Status::CulledInside && ready->patches[3].result.mesh.indices.empty());
    CHECK(ready->patches[1].result.origin.y - ready->patches[0].result.origin.y == 4.0);
    const auto firstToken = ready->token;
    CHECK(!stream.Commit({owner, 2}));
    CHECK(stream.Commit(firstToken) && !stream.Ready());
    CHECK(stream.Displayed() && *stream.Displayed() == firstToken);

    request = Request();
    CHECK(stream.Submit(owner, 2, request) == S::SubmitStatus::Queued);
    auto old = stream.TakeWork();
    CHECK(old.has_value());
    CHECK(stream.Submit(owner, 3, request) == S::SubmitStatus::Queued);
    CHECK(stream.Submit(owner, 4, request) == S::SubmitStatus::Queued);
    CHECK(stream.Submit(owner, 3, request) == S::SubmitStatus::Stale);
    CHECK(!stream.TakeWork() && *stream.Displayed() == firstToken);
    CHECK(stream.Finish(S::Bake(std::move(*old), Flat)) == S::FinishStatus::Stale && !stream.Ready());
    auto latest = stream.TakeWork();
    CHECK(latest && (latest->Id() == S::Token{owner, 4}));
    CHECK(stream.Finish(S::Bake(std::move(*latest), Flat)) == S::FinishStatus::Ready);
    CHECK(stream.Discard({owner, 4}) && !stream.Ready() && *stream.Displayed() == firstToken);

    CHECK(stream.Submit(owner, 5, request) == S::SubmitStatus::Queued);
    auto stale = stream.TakeWork();
    request.chunks[1] = request.chunks[0];
    CHECK(stream.Submit(owner, 6, request) == S::SubmitStatus::InvalidRequest);
    CHECK(stream.Finish(S::Bake(std::move(*stale), Flat)) == S::FinishStatus::Stale && !stream.TakeWork());
    CHECK(!stream.Ready() && *stream.Displayed() == firstToken);
    CHECK(stream.Submit(owner, 6, Request()) == S::SubmitStatus::Stale);

    request = Request();
    request.chunks[2] = {(std::numeric_limits<std::int64_t>::max)(), 0, 0};
    CHECK(stream.Submit(owner, 7, request) == S::SubmitStatus::Queued);
    auto bad = stream.TakeWork();
    CHECK(stream.Finish(S::Bake(std::move(*bad), Flat)) == S::FinishStatus::Failed);
    CHECK(!stream.Ready() && *stream.Displayed() == firstToken); // first two tiles built, third failed

    request = Request();
    request.patch.maxSamples = 125; // Corner evaluations only, insufficient for visible surface normals.
    CHECK(stream.Submit(owner, 8, request) == S::SubmitStatus::Queued);
    auto tooHeavy = stream.TakeWork();
    auto overBudget = S::Bake(std::move(*tooHeavy), Flat);
    CHECK(overBudget.Error() == G::Status::LimitExceeded && !overBudget.Result());
    // Start a fresh coordinator to prove completions cannot cross owners.
    S::Coordinator other;
    const auto otherOwner = other.OpenOwner();
    CHECK(otherOwner != owner && other.Submit(otherOwner, 8, Request()) == S::SubmitStatus::Queued);
    auto foreign = other.TakeWork();
    CHECK(stream.Finish(S::Bake(std::move(*foreign), Flat)) == S::FinishStatus::Unexpected);
    CHECK(stream.Cancel(owner) && !stream.Cancel(owner));
    CHECK(stream.Submit(owner, 9, Request()) == S::SubmitStatus::Stale);
    CHECK(!stream.Ready() && *stream.Displayed() == firstToken);

    const auto nextOwner = stream.OpenOwner();
    CHECK(nextOwner != owner && stream.Submit(nextOwner, 1, Request()) == S::SubmitStatus::Queued);
    CHECK(!stream.TakeWork()); // Cancel does not make a physically running worker slot available.
    CHECK(stream.Finish(std::move(overBudget)) == S::FinishStatus::Stale);
    auto throwing = stream.TakeWork();
    CHECK(throwing.has_value());
    const auto throwingHeight = [](F::Vec3, std::uint32_t) -> P::Elevation { throw 1; };
    auto callbackFailure = S::Bake(std::move(*throwing), throwingHeight);
    CHECK(callbackFailure.Error() == G::Status::InvalidSample && !callbackFailure.Result());
    CHECK(stream.Finish(std::move(callbackFailure)) == S::FinishStatus::Failed);
    CHECK(!stream.Ready() && *stream.Displayed() == firstToken);

    S::Coordinator scene;
    const auto a = scene.OpenOwner();
    CHECK(scene.Submit(a, 1, Request()) == S::SubmitStatus::Queued);
    auto beforeCancel = scene.TakeWork();
    CHECK(scene.Cancel(a));
    const auto b = scene.OpenOwner();
    auto empty = Request();
    empty.chunks = {{4, 0, 0}, {0, 0, 0}}; // Old renderable slots must be replaceable by empty ones.
    CHECK(scene.Submit(b, 1, empty) == S::SubmitStatus::Queued && !scene.TakeWork());
    CHECK(scene.Finish(S::Bake(std::move(*beforeCancel), Flat)) == S::FinishStatus::Stale);
    auto afterCancel = scene.TakeWork();
    CHECK(afterCancel && scene.Finish(S::Bake(std::move(*afterCancel), Flat)) == S::FinishStatus::Ready);
    CHECK(scene.Ready()->patches.size() == 2 && scene.Ready()->patches[0].result.mesh.indices.empty());
    CHECK(!scene.Commit({a, 1}));
    CHECK(scene.Commit({b, 1}) && scene.Displayed()->owner == b);
    auto huge = Request();
    huge.chunks.resize(9);
    CHECK(scene.Submit(b, 2, huge) == S::SubmitStatus::InvalidRequest);
    CHECK(scene.Displayed()->revision == 1);
    huge.chunks = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
    huge.patch.cellsPerAxis = 64;
    CHECK(scene.Submit(b, 3, huge) == S::SubmitStatus::InvalidRequest && !scene.TakeWork());
    CHECK(scene.Submit(b, 4, empty) == S::SubmitStatus::Queued);
    auto queued = scene.TakeWork();
    CHECK(scene.Finish(S::Bake(std::move(*queued), Flat)) == S::FinishStatus::Ready && scene.Ready());
    CHECK(scene.Cancel(b) && !scene.Ready() && !scene.Commit({b, 4}));
    CHECK(scene.Displayed()->revision == 1);

    // The worker scheduler may fail to launch after TakeWork(). Reject a wrong
    // failure token and release only the matching job so queued work can progress.
    const auto launchOwner = scene.OpenOwner();
    CHECK(scene.Submit(launchOwner, 1, empty) == S::SubmitStatus::Queued);
    const auto neverLaunched = scene.TakeWork();
    CHECK(neverLaunched.has_value());
    CHECK(scene.Submit(launchOwner, 2, empty) == S::SubmitStatus::Queued);
    CHECK(scene.Fail({launchOwner, 2}) == S::FinishStatus::Unexpected && !scene.TakeWork());
    CHECK(scene.Fail(neverLaunched->Id()) == S::FinishStatus::Stale);
    auto replacement = scene.TakeWork();
    CHECK(replacement && replacement->Id().revision == 2);
    CHECK(scene.Fail(replacement->Id()) == S::FinishStatus::Failed);
    CHECK(!scene.Ready() && !scene.TakeWork() && scene.Displayed()->revision == 1);

    // A stale completion can arrive while the owner is holding a newer request,
    // but before it can launch. Hold real CPU extraction at its first sample
    // to enforce that order without timing assumptions.
    S::Coordinator sequencing;
    const auto sameOwner = sequencing.OpenOwner();
    CHECK(sequencing.Submit(sameOwner, 9, Request()) == S::SubmitStatus::Queued);
    auto inFlight = sequencing.TakeWork();
    CHECK(inFlight.has_value());
    const auto inFlightId = inFlight->Id();
    std::promise<void> started, resume;
    auto entered = started.get_future();
    auto held = std::async(std::launch::async,
        [work = std::move(*inFlight), &started, go = resume.get_future()]() mutable
        {
            bool firstSample = true;
            return S::Bake(std::move(work), [&](F::Vec3 p, std::uint32_t seed)
            {
                if (std::exchange(firstSample, false))
                {
                    started.set_value();
                    go.get();
                }
                return Flat(p, seed);
            });
        });
    entered.get();
    CHECK(sequencing.Submit(sameOwner, 10, Request()) == S::SubmitStatus::Queued);
    CHECK(!sequencing.TakeWork() && !sequencing.Commit(inFlightId));
    resume.set_value();
    CHECK(sequencing.Finish(held.get()) == S::FinishStatus::Stale);
    auto current = sequencing.TakeWork();
    CHECK(current && current->Id().revision == 10);
    CHECK(sequencing.Fail(inFlightId) == S::FinishStatus::Unexpected);
    CHECK(sequencing.Finish(S::Bake(std::move(*current), Flat)) == S::FinishStatus::Ready);
    CHECK(!sequencing.Discard(inFlightId) && !sequencing.Commit(inFlightId));
    CHECK(sequencing.Commit({sameOwner, 10}) && sequencing.Displayed()->revision == 10);

    // A scene owner may actually be destroyed while the worker is still active.
    // Its only capture is the moved Work and a test gate, never the Coordinator.
    std::optional<S::Coordinator> dying(std::in_place);
    const auto dyingOwner = dying->OpenOwner();
    CHECK(dying->Submit(dyingOwner, 1, Request()) == S::SubmitStatus::Queued);
    auto dyingWork = dying->TakeWork();
    CHECK(dyingWork.has_value());
    std::promise<void> quitStarted, quitResume;
    auto workerActive = quitStarted.get_future();
    auto worker = std::async(std::launch::async,
        [work = std::move(*dyingWork), &quitStarted, go = quitResume.get_future()]() mutable
        {
            quitStarted.set_value();
            go.get();
            return S::Bake(std::move(work), Flat);
        });
    workerActive.get();
    CHECK(dying->Cancel(dyingOwner));
    dying.reset();
    S::Coordinator newScene;
    const auto sceneOwner = newScene.OpenOwner();
    CHECK(sceneOwner != dyingOwner && newScene.Submit(sceneOwner, 1, Request()) == S::SubmitStatus::Queued);
    auto newSceneWork = newScene.TakeWork();
    CHECK(newSceneWork.has_value());
    quitResume.set_value();
    CHECK(newScene.Finish(worker.get()) == S::FinishStatus::Unexpected);
    CHECK(newScene.Finish(S::Bake(std::move(*newSceneWork), Flat)) == S::FinishStatus::Ready);
    CHECK(newScene.Commit({sceneOwner, 1}) && newScene.Displayed()->owner == sceneOwner);

    std::printf("planet_patch_stream: %u checks passed\n", checks);
}
