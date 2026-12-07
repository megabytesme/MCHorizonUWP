#include "McpScopedLauncherJobs.h"
#include "McpScopedRendererUpdate.h"
#include <cassert>
#include <functional>
#include <thread>
#include <vector>
using Jobs = McpScopedLauncherJobs;
struct Counts { std::atomic<int> starts{0}, finishes{0}, drops{0}; bool allow = true; };
struct Context { Counts* counts; };
int __cdecl start(void* raw) { auto& c = *static_cast<Context*>(raw)->counts; ++c.starts; return c.allow ? 1 : 0; }
void __cdecl finish(void* raw) { ++static_cast<Context*>(raw)->counts->finishes; }
void __cdecl release(void* raw) { auto c = static_cast<Context*>(raw); ++c->counts->drops; delete c; }
std::unique_ptr<Jobs::Permit> permit(Counts& counts) {
    return std::unique_ptr<Jobs::Permit>(new Jobs::Permit(new Context{ &counts }, start, finish, release));
}
int main() {
    {
        std::vector<int> order;
        auto run = [&](int fail_at) {
            order.clear();
            return mcp_scoped_renderer_update(
                [&] { order.push_back(1); if (fail_at == 1) throw 1; },
                [&] { order.push_back(2); if (fail_at == 2) throw 2; },
                [&] { order.push_back(3); if (fail_at == 3) throw 3; });
        };
        assert(run(0) == McpScopedRendererUpdate::Completed && order == std::vector<int>({1, 2, 3}));
        assert(run(1) == McpScopedRendererUpdate::Uncertain && order == std::vector<int>({1}));
        assert(run(2) == McpScopedRendererUpdate::Uncertain && order == std::vector<int>({1, 2}));
        assert(run(3) == McpScopedRendererUpdate::Uncertain && order == std::vector<int>({1, 2, 3}));
    }
    const uint8_t index = '3', bad = 'x';
    assert(Jobs::valid_action(3, &index, 1));
    assert(!Jobs::valid_action(2, &index, 1));
    assert(!Jobs::valid_action(4, &index, 1));
    assert(!Jobs::valid_action(3, nullptr, 1));
    assert(!Jobs::valid_action(3, &index, 0));
    assert(!Jobs::valid_action(3, &index, 2));
    assert(!Jobs::valid_action(3, &bad, 1));
    Counts c; Jobs jobs; size_t written = 0; unsigned char buffer[128]{};
    // Expiry or cancellation while queued prevents the synchronous effect.
    {
        int effects = 0;
        auto expired = jobs.create(permit(c), 10, 100); assert(expired);
        assert(!Jobs::execute(expired, [&] { ++effects; return std::string("changed"); }, [] { return uint64_t(110); }));
        assert(jobs.poll(expired->id, 111, buffer, sizeof(buffer), &written) == -3);
        expired.reset();
        auto cancelled = jobs.create(permit(c), 200, 100); assert(cancelled);
        assert(jobs.cancel(cancelled->id, 201) == 0);
        assert(!Jobs::execute(cancelled, [&] { ++effects; return std::string("changed"); }, [] { return uint64_t(202); }));
        assert(jobs.poll(cancelled->id, 203, buffer, sizeof(buffer), &written) == -3);
        cancelled.reset();
        assert(effects == 0 && c.starts == 0 && c.finishes == 0 && c.drops == 2);
        c.drops = 0;
    }
    auto job = jobs.create(permit(c), 1000, 1000); assert(job);
    assert(Jobs::execute(job, [] { return std::string("snapshot"); }, [] { return uint64_t(1001); }));
    assert(c.starts == 1 && c.finishes == 1 && c.drops == 0);
    assert(!Jobs::execute(job, [] { assert(false); return std::string(); }, [] { return uint64_t(1001); }));
    assert(jobs.poll(job->id, 1002, buffer, 1, &written) == -2 && written == 8);
    assert(jobs.poll(job->id, 1002, buffer, sizeof(buffer), &written) == 1 && written == 8);
    assert(c.drops == 0); job.reset(); assert(c.drops == 1);
    c.allow = false; job = jobs.create(permit(c), 2000, 1000); assert(job);
    assert(!Jobs::execute(job, [] { assert(false); return std::string(); }, [] { return uint64_t(2001); }));
    assert(jobs.poll(job->id, 2002, buffer, sizeof(buffer), &written) == -3);
    job.reset(); assert(c.starts == 2 && c.finishes == 1 && c.drops == 2); c.allow = true;
    job = jobs.create(permit(c), 3000, 1000); assert(job);
    assert(Jobs::execute(job, []()->std::string { throw 1; }, [] { return uint64_t(3001); }));
    assert(c.finishes == 2); assert(jobs.poll(job->id, 3002, buffer, sizeof(buffer), &written) == 1);
    job.reset(); assert(c.drops == 3);
    // A worker may poll/cancel while UI is reading: no UI jobs/authority mutex
    // is held. Running cancellation reports unconfirmed rather than success.
    std::atomic<bool> entered{ false }, resume{ false }; job = jobs.create(permit(c), 4000, 1000);
    std::thread ui([job, &entered, &resume] {
        assert(Jobs::execute(job, [&] { entered = true; while (!resume.load()) std::this_thread::yield(); return std::string("done"); }, [] { return uint64_t(4001); }));
    });
    while (!entered.load()) std::this_thread::yield();
    assert(jobs.cancel(job->id, 4002) == 2); assert(jobs.poll(job->id, 4002, buffer, sizeof(buffer), &written) == 2);
    resume = true; ui.join(); assert(jobs.poll(job->id, 4003, buffer, sizeof(buffer), &written) == 1); job.reset();
    // Cancel/poll/prune never frees capacity retained by stalled UI captures.
    std::vector<std::shared_ptr<Jobs::Job>> posted;
    const int base_drops = c.drops.load();
    for (int i = 0; i < 16; ++i) {
        auto pending = jobs.create(permit(c), 5000, 1000); assert(pending); posted.push_back(pending);
        assert(jobs.cancel(pending->id, 5001) == 0);
        if (i % 2 == 0) assert(jobs.poll(pending->id, 5002, buffer, sizeof(buffer), &written) == -3);
    }
    for (int i = 0; i < 128; ++i) assert(!jobs.create(permit(c), 100000 + i, 1000));
    assert(c.drops == base_drops + 128);
    assert(!Jobs::execute(posted.back(), [] { assert(false); return std::string(); }, [] { return uint64_t(100200); }));
    posted.pop_back(); job = jobs.create(permit(c), 100201, 1000); assert(job);
    assert(jobs.cancel(job->id, 100202) == 0); assert(jobs.poll(job->id, 100203, buffer, sizeof(buffer), &written) == -3); job.reset();
    posted.clear(); assert(c.drops == base_drops + 128 + 17);
    // Posted callback remains safe after manager destruction, because static
    // execute owns Job and never dereferences the destroyed queue.
    std::shared_ptr<Jobs::Job> retained;
    { Jobs temporary; retained = temporary.create(permit(c), 200000, 1000); assert(retained); }
    assert(Jobs::execute(retained, [] { return std::string("orphan"); }, [] { return uint64_t(200001); }));
    retained.reset(); assert(c.starts == c.finishes + 1); // denied start had no finish
}
