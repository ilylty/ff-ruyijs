#ifndef RUYIJS_CRASH_DIAG_H
#define RUYIJS_CRASH_DIAG_H

namespace ruyijs {
// Registers a zero-overhead fatal crash handler (Windows SEH) that writes the
// faulting address, access kind, and symbolized stack frames to stderr before
// terminating, so native crashes (e.g. 0xC0000005) surface exact file:line info.
void InstallCrashDiagnostics();
}  // namespace ruyijs

#endif
