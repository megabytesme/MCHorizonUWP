#include "McpLauncherJobs.h"
#include <atomic>
#include <cassert>
#include <functional>
#include <thread>
#include <vector>

int main() {
    McpLauncherJobs jobs;
    assert(!jobs.create(1, "", 1000, 100));
    jobs.activate();
    std::atomic<unsigned> effects{0};
    auto act = [&] { ++effects; return std::string("done"); };
    auto expired = jobs.create(1, "", 1000, 100);
    assert(expired && !jobs.execute(expired, act, [] { return uint64_t(1100); }));
    size_t n = 0; unsigned char out[64]{};
    assert(jobs.poll(expired->id, 1101, out, sizeof(out), &n) == -3);
    auto cancelled = jobs.create(1, "", 2000, 1000);
    assert(cancelled && jobs.cancel(cancelled->id, 2001) == 0);
    assert(!jobs.execute(cancelled, act, [] { return uint64_t(2002); }));
    assert(jobs.poll(cancelled->id, 2002, out, sizeof(out), &n) == -3);
    auto invalidated = jobs.create(1, "", 2500, 1000); assert(invalidated);
    jobs.invalidate(2501); jobs.activate();
    assert(!jobs.execute(invalidated, act, [] { return uint64_t(2502); }));
    assert(jobs.poll(invalidated->id, 2502, out, sizeof(out), &n) == -3);
    assert(effects.load() == 0);
    auto running = jobs.create(1, "", 3000, 1000); assert(running);
    std::atomic<bool> entered{false}, release{false}, revoker_started{false}, revoke_returned{false};
    std::thread worker([&] {
        assert(jobs.execute(running, [&] {
            entered.store(true); while (!release.load()) std::this_thread::yield(); return act();
        }, [] { return uint64_t(3001); }));
    });
    while (!entered.load()) std::this_thread::yield();
    assert(!jobs.try_invalidate(3002)); // no wait while the UI effect is stalled
    assert(jobs.cancel(running->id, 3002) == 2);
    assert(jobs.poll(running->id, 9000, out, sizeof(out), &n) == 2);
    assert(!jobs.create(1, "", 3002, 1000));
    std::thread revoker([&] { revoker_started.store(true); jobs.invalidate(3003); revoke_returned.store(true); });
    while (!revoker_started.load()) std::this_thread::yield();
    assert(!revoke_returned.load());
    release.store(true); worker.join(); revoker.join();
    assert(revoke_returned.load() && effects.load() == 1);
    assert(jobs.poll(running->id, 9002, out, 1, &n) == -2 && n == 4);
    assert(jobs.poll(running->id, 9002, out, sizeof(out), &n) == 1 && n == 4);
    assert(jobs.poll(running->id, 9002, out, sizeof(out), &n) == -1);
    assert(!jobs.create(1, "", 10000, 1000));
    jobs.activate();
    // Finished fixture handles retain capacity just as posted UI captures do.
    expired.reset(); cancelled.reset(); invalidated.reset(); running.reset();
    std::vector<std::shared_ptr<McpLauncherJobs::Job>> pending;
    for (unsigned i = 0; i < 16; ++i) { auto j = jobs.create(1, "", 10000, 1000); assert(j); pending.push_back(j); }
    assert(!jobs.create(1, "", 10000, 1000));
    for (auto& j : pending) assert(jobs.cancel(j->id, 10001) == 0);
    for (auto& j : pending) assert(jobs.poll(j->id, 10002, out, sizeof(out), &n) == -3);

    // A stalled UI must not admit an unbounded number of dispatcher closures
    // through repeated cancel/poll or terminal pruning of their map entries.
    pending.clear();
    std::vector<std::function<void()>> posted;
    for (unsigned i = 0; i < 16; ++i) {
        auto job = jobs.create(1, "", 20000, 1000); assert(job);
        posted.emplace_back([&jobs, job, &act] {
            assert(!jobs.execute(job, act, [] { return uint64_t(20002); }));
        });
        assert(jobs.cancel(job->id, 20001) == 0);
        if ((i % 2) == 0) assert(jobs.poll(job->id, 20002, out, sizeof(out), &n) == -3);
    }
    for (unsigned i = 0; i < 128; ++i) assert(!jobs.create(1, "", 100000 + i, 1000));
    // Processing a cancelled callback cannot execute its effect. Only dropping
    // the last retained closure frees one slot, even after all map entries go.
    posted.back()();
    assert(!jobs.create(1, "", 100200, 1000));
    posted.pop_back();
    auto replacement = jobs.create(1, "", 100201, 1000); assert(replacement);
    assert(!jobs.create(1, "", 100202, 1000));
    assert(jobs.cancel(replacement->id, 100203) == 0);
    assert(jobs.poll(replacement->id, 100204, out, sizeof(out), &n) == -3);
    replacement.reset();
    // Release a capture on a worker, without acquiring the manager's mutex.
    auto retired = std::move(posted.back()); posted.pop_back();
    std::thread retire([capture = std::move(retired)]() mutable { capture = {}; });
    retire.join();
    posted.clear();
    assert(effects.load() == 1);

    // Capacity state survives manager destruction until the last job owner is
    // released; the lease must not reference the destroyed manager or mutex.
    std::shared_ptr<McpLauncherJobs::Job> orphan;
    {
        McpLauncherJobs temporary; temporary.activate();
        orphan = temporary.create(1, "", 1000, 1000); assert(orphan);
    }
    std::thread orphan_cleanup([job = std::move(orphan)]() mutable { job.reset(); });
    orphan_cleanup.join();
}
