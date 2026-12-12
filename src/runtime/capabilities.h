#ifndef RUYIJS_CAPABILITIES_H
#define RUYIJS_CAPABILITIES_H

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ruyijs {

enum class DomainId : uint8_t {
  Security = 0,
  Audio,
  Workers,
  Crypto,
  TrustedTypes,
  Geometry,
  FontLoading,
  Canvas,
  Graphics,       // WebGL
  Styling,
  Rtc,
  Media,
  IndexedDB,
  Gpu,            // WebGPU
  Permissions,
  Geolocation,
  Speech,
  Broadcast,
  Messaging,
  Clipboard,
  Credentials,
  Locks,
  WakeLock,
  Midi,
  Gamepad,
  Animation,
  ServiceWorker,
  Observers,
  Count
};

enum class DomainMode : uint8_t {
  Off = 0,
  Lazy = 1,
  Full = 2,
};

struct CapabilityProfile {
  std::string name = "full";
  std::array<DomainMode, size_t(DomainId::Count)> domains{};
  bool blockStylesheets = false;
  bool blockImages = false;
  bool blockFonts = false;
  bool blockMedia = false;
  bool blockIframes = false;
  bool blockScripts = false;
  bool allowOnly = false;
  bool skipPrototypeOrdering = false;
  uint32_t maxHeapMB = 0;  // 0 = engine default
  std::vector<std::string> blockUrls;
  std::vector<std::string> allowUrls;

  CapabilityProfile();

  DomainMode Mode(DomainId id) const { return domains[size_t(id)]; }
  void SetMode(DomainId id, DomainMode mode) { domains[size_t(id)] = mode; }
  bool Enabled(DomainId id) const { return Mode(id) != DomainMode::Off; }
  bool Eager(DomainId id) const { return Mode(id) == DomainMode::Full; }
  bool Lazy(DomainId id) const { return Mode(id) == DomainMode::Lazy; }
  bool AnyLazy() const;

  bool HasResourceFilters() const {
    return blockStylesheets || blockImages || blockFonts || blockMedia ||
           blockIframes || blockScripts || allowOnly || !blockUrls.empty();
  }
  bool ShouldBlockUrl(std::string_view url) const;
  bool ShouldBlockRequest(const char* initiator, std::string_view url) const;
};

const char* DomainName(DomainId id);
bool ParseDomainName(std::string_view name, DomainId* out);
bool ApplyPreset(std::string_view preset, CapabilityProfile* out);
bool ParseCapabilityProfile(const std::string& spec, CapabilityProfile* out, std::string* error);

// Thread-local active profile for the current session thread.
const CapabilityProfile& CurrentCapabilities();
void SetCurrentCapabilities(const CapabilityProfile* profile);

class ScopedCapabilities final {
 public:
  explicit ScopedCapabilities(const CapabilityProfile& profile);
  ~ScopedCapabilities();
  ScopedCapabilities(const ScopedCapabilities&) = delete;
  ScopedCapabilities& operator=(const ScopedCapabilities&) = delete;
 private:
  const CapabilityProfile* previous_;
};

// Per-session domain activation tracker (used by SiteProfiler / capabilities introspection).
void ResetSessionDomainUsage();
void MarkDomainMaterialized(DomainId id);
uint32_t SessionMaterializedDomains();

}  // namespace ruyijs
#endif
