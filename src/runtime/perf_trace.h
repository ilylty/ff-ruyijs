#ifndef RUYIJS_PERF_TRACE_H
#define RUYIJS_PERF_TRACE_H
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace ruyijs {
inline bool PerfTraceEnabled() {
  static const bool enabled = [] {
    const char* v = std::getenv("RUYIJS_PERF_TRACE");
    return v && v[0] != '\0' && v[0] != '0';
  }();
  return enabled;
}

class PerfScope final {
 public:
  explicit PerfScope(const char* label) : label_(label), active_(PerfTraceEnabled()) {
    if (active_) start_ = std::chrono::steady_clock::now();
  }
  ~PerfScope() {
    if (!active_) return;
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - start_)
                        .count();
    std::fprintf(stderr, "[perf] %-28s %7.3f ms\n", label_, double(us) / 1000.0);
  }
 private:
  const char* label_;
  bool active_;
  std::chrono::steady_clock::time_point start_;
};
}  // namespace ruyijs
#endif
