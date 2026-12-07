#include "McpCompletion.h"
#include <cassert>
#include <stdexcept>

struct Evidence { unsigned releases = 0; bool socket_closed = false; };
void __cdecl release(void* pointer) {
    auto& evidence = *static_cast<Evidence*>(pointer);
    assert(evidence.socket_closed);
    ++evidence.releases;
}
void __cdecl throws(void* pointer) { release(pointer); throw std::runtime_error("cleanup fault"); }
int main() {
    Evidence normal, rejected, error;
    {
        HorizonMcpCompletion completion;
        assert(!completion.attach(nullptr, release));
        assert(!completion.attach(&normal, nullptr));
        assert(completion.attach(&normal, release));
        assert(!completion.attach(&rejected, release)); // caller retains rejected owner
        assert(normal.releases == 0 && rejected.releases == 0);
        normal.socket_closed = true;
    }
    assert(normal.releases == 1 && rejected.releases == 0);
    try {
        HorizonMcpCompletion completion;
        assert(completion.attach(&error, throws));
        error.socket_closed = true;
        throw std::runtime_error("handler/flush failure");
    } catch (const std::runtime_error&) {}
    assert(error.releases == 1); // cleanup exception cannot escape destructor
    { HorizonMcpCompletion empty; }
}
