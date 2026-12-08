// no-trace build: the Pro standalone trace engine hooks live in
// js/src/vm/StandaloneTracePro.cpp, which this branch removes together with the
// rest of the trace commit. The host-side adapter keeps its public shape so
// every call site still compiles, and every entry point is a no-op.
#include "runtime/pro_standalone_trace.h"

namespace ruyijs {

ProStandaloneTraceGuard::ProStandaloneTraceGuard() {}
ProStandaloneTraceGuard::~ProStandaloneTraceGuard() {}

namespace pro_trace {

bool Configure(int, char**) { return true; }

bool Configure(const std::vector<std::string>&) { return true; }

void Start() {}
void Stop() {}
void EmitPageEvents(const std::string&) {}

void Registry(const char*, const char*, const char*, const char*, const char*,
              const char*, const char*, const char*, const char*, const char*) {}

}

}
