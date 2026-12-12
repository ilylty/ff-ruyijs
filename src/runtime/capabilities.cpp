#include "runtime/capabilities.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace ruyijs {
namespace {

constexpr const char* kDomainNames[] = {
    "security", "audio", "workers", "crypto", "trusted_types", "geometry",
    "font_loading", "canvas", "webgl", "styling", "rtc", "media",
    "indexeddb", "gpu", "permissions", "geolocation", "speech", "broadcast",
    "messaging", "clipboard", "credentials", "locks", "wake_lock", "midi",
    "gamepad", "animation", "service_worker", "observers",
};
static_assert(std::size(kDomainNames) == size_t(DomainId::Count));

// Peripheral domains deferred in the "lazy" preset (100% Firefox WebIDL parity
// via PageResolve + lazy Navigator/Canvas hooks + PageEnumerate materialization).
constexpr DomainId kLazyDefaultDomains[] = {
    DomainId::Audio,
    DomainId::TrustedTypes,
    DomainId::Graphics,
    DomainId::Rtc,
    DomainId::IndexedDB,
    DomainId::Gpu,
    DomainId::Permissions,
    DomainId::Geolocation,
    DomainId::Speech,
    DomainId::Broadcast,
    DomainId::Clipboard,
    DomainId::Credentials,
    DomainId::Locks,
    DomainId::WakeLock,
    DomainId::Midi,
    DomainId::Gamepad,
    DomainId::Animation,
    DomainId::ServiceWorker,
};

// Rare hardware/app APIs turned off in the "balanced" / "automation" preset.
constexpr DomainId kBalancedOffDomains[] = {
    DomainId::Audio,
    DomainId::TrustedTypes,
    DomainId::Graphics,
    DomainId::Rtc,
    DomainId::IndexedDB,
    DomainId::Gpu,
    DomainId::Permissions,
    DomainId::Geolocation,
    DomainId::Speech,
    DomainId::Broadcast,
    DomainId::Clipboard,
    DomainId::Credentials,
    DomainId::Locks,
    DomainId::WakeLock,
    DomainId::Midi,
    DomainId::Gamepad,
    DomainId::Animation,
    DomainId::ServiceWorker,
};

// Extreme Cobalt-style preset: keep only Core Kernel + crypto + messaging + observers.
constexpr DomainId kCobaltKeepDomains[] = {
    DomainId::Crypto,
    DomainId::Messaging,
    DomainId::Observers,
};

std::string LowerAscii(std::string_view input) {
  std::string out(input);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  }
  return out;
}

bool MatchesPattern(std::string_view url, std::string_view pattern) {
  if (pattern.empty()) return false;
  // Simple glob '*' support; if no '*', substring match.
  if (pattern.find('*') == std::string_view::npos) {
    return url.find(pattern) != std::string_view::npos;
  }
  size_t ui = 0, pi = 0, star = std::string_view::npos, match = 0;
  while (ui < url.size()) {
    if (pi < pattern.size() && pattern[pi] == url[ui]) {
      ++ui; ++pi;
    } else if (pi < pattern.size() && pattern[pi] == '*') {
      star = pi++;
      match = ui;
    } else if (star != std::string_view::npos) {
      pi = star + 1;
      ui = ++match;
    } else {
      return false;
    }
  }
  while (pi < pattern.size() && pattern[pi] == '*') ++pi;
  return pi == pattern.size();
}

bool HasExtension(std::string_view url, std::initializer_list<const char*> exts) {
  const size_t q = url.find_first_of("?#");
  std::string_view path = (q == std::string_view::npos) ? url : url.substr(0, q);
  for (const char* ext : exts) {
    const size_t elen = std::strlen(ext);
    if (path.size() < elen) continue;
    bool match = true;
    for (size_t i = 0; i < elen; ++i) {
      char a = path[path.size() - elen + i];
      if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
      if (a != ext[i]) { match = false; break; }
    }
    if (match) return true;
  }
  return false;
}

// Tiny zero-exception JSON parser for CapabilityProfile specs.
class JsonReader final {
 public:
  explicit JsonReader(std::string_view text) : s_(text) {}

  void SkipWs() {
    while (pos_ < s_.size() &&
           (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
      ++pos_;
    }
  }
  bool AtEnd() { SkipWs(); return pos_ >= s_.size(); }
  char Peek() { SkipWs(); return pos_ < s_.size() ? s_[pos_] : '\0'; }
  bool Consume(char c) {
    SkipWs();
    if (pos_ < s_.size() && s_[pos_] == c) { ++pos_; return true; }
    return false;
  }
  bool ReadString(std::string* out) {
    SkipWs();
    if (pos_ >= s_.size() || s_[pos_] != '"') return false;
    ++pos_;
    out->clear();
    while (pos_ < s_.size()) {
      char c = s_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= s_.size()) return false;
        char e = s_[pos_++];
        switch (e) {
          case '"': case '\\': case '/': out->push_back(e); break;
          case 'b': out->push_back('\b'); break;
          case 'f': out->push_back('\f'); break;
          case 'n': out->push_back('\n'); break;
          case 'r': out->push_back('\r'); break;
          case 't': out->push_back('\t'); break;
          default: out->push_back(e); break;
        }
      } else {
        out->push_back(c);
      }
    }
    return false;
  }
  bool ReadBool(bool* out) {
    SkipWs();
    if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; *out = true; return true; }
    if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; *out = false; return true; }
    return false;
  }
  bool ReadUint(uint32_t* out) {
    SkipWs();
    if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
    uint64_t val = 0;
    while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
      val = val * 10 + uint64_t(s_[pos_++] - '0');
      if (val > 0xFFFFFFFFULL) return false;
    }
    *out = uint32_t(val);
    return true;
  }
  bool ReadStringArray(std::vector<std::string>* out) {
    if (!Consume('[')) return false;
    if (Consume(']')) return true;
    while (true) {
      std::string item;
      if (!ReadString(&item)) return false;
      out->push_back(std::move(item));
      if (Consume(']')) return true;
      if (!Consume(',')) return false;
    }
  }
  bool SkipValue() {
    char c = Peek();
    if (c == '"') { std::string tmp; return ReadString(&tmp); }
    if (c == 't' || c == 'f') { bool tmp; return ReadBool(&tmp); }
    if (c == 'n' && s_.compare(pos_, 4, "null") == 0) { pos_ += 4; return true; }
    if (c == '[') {
      Consume('[');
      if (Consume(']')) return true;
      while (true) {
        if (!SkipValue()) return false;
        if (Consume(']')) return true;
        if (!Consume(',')) return false;
      }
    }
    if (c == '{') {
      Consume('{');
      if (Consume('}')) return true;
      while (true) {
        std::string k;
        if (!ReadString(&k) || !Consume(':') || !SkipValue()) return false;
        if (Consume('}')) return true;
        if (!Consume(',')) return false;
      }
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      if (c == '-') ++pos_;
      while (pos_ < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[pos_])) ||
             s_[pos_] == '.' || s_[pos_] == 'e' || s_[pos_] == 'E' || s_[pos_] == '+' || s_[pos_] == '-')) {
        ++pos_;
      }
      return true;
    }
    return false;
  }
 private:
  std::string_view s_;
  size_t pos_ = 0;
};

const CapabilityProfile& DefaultProfile() {
  static const CapabilityProfile kDefault;
  return kDefault;
}

thread_local const CapabilityProfile* gCurrentCapabilities = nullptr;
thread_local uint32_t gMaterializedDomains = 0;

}  // namespace

CapabilityProfile::CapabilityProfile() {
  domains.fill(DomainMode::Full);
}

bool CapabilityProfile::AnyLazy() const {
  for (DomainMode m : domains) {
    if (m == DomainMode::Lazy) return true;
  }
  return false;
}

bool CapabilityProfile::ShouldBlockUrl(std::string_view url) const {
  if (url.empty()) return false;
  for (const auto& allow : allowUrls) {
    if (MatchesPattern(url, allow)) return false;
  }
  if (allowOnly) return true;
  for (const auto& deny : blockUrls) {
    if (MatchesPattern(url, deny)) return true;
  }
  return false;
}

bool CapabilityProfile::ShouldBlockRequest(const char* initiator, std::string_view url) const {
  if (!HasResourceFilters()) return false;
  // Never block data: or blob: URLs via network category filters unless explicit URL rule matches.
  if (url.rfind("data:", 0) == 0 || url.rfind("blob:", 0) == 0) return false;
  // Explicit allowlist overrides resource category blocks too.
  for (const auto& allow : allowUrls) {
    if (MatchesPattern(url, allow)) return false;
  }
  const std::string_view init = initiator ? std::string_view(initiator) : std::string_view();
  if (blockStylesheets && (init == "link" || init == "stylesheet" || HasExtension(url, {".css"}))) {
    return true;
  }
  if (blockImages && (init == "img" || init == "image" ||
                      HasExtension(url, {".png", ".jpg", ".jpeg", ".gif", ".webp", ".avif", ".ico", ".bmp"}))) {
    return true;
  }
  if (blockFonts && (init == "font" || HasExtension(url, {".woff", ".woff2", ".ttf", ".otf", ".eot"}))) {
    return true;
  }
  if (blockMedia && (init == "audio" || init == "video" || init == "media" ||
                     HasExtension(url, {".mp4", ".webm", ".mp3", ".ogg", ".wav", ".m3u8", ".ts"}))) {
    return true;
  }
  if (blockIframes && init == "iframe") {
    return true;
  }
  if (blockScripts && init == "script") {
    return true;
  }
  if (allowOnly) return true;
  for (const auto& deny : blockUrls) {
    if (MatchesPattern(url, deny)) return true;
  }
  return false;
}

const char* DomainName(DomainId id) {
  const size_t idx = size_t(id);
  return idx < std::size(kDomainNames) ? kDomainNames[idx] : "";
}

bool ParseDomainName(std::string_view name, DomainId* out) {
  const std::string lower = LowerAscii(name);
  if (lower == "graphics" || lower == "web_graphics") { *out = DomainId::Graphics; return true; }
  if (lower == "web_gpu" || lower == "webgpu") { *out = DomainId::Gpu; return true; }
  if (lower == "web_audio") { *out = DomainId::Audio; return true; }
  if (lower == "web_rtc" || lower == "webrtc") { *out = DomainId::Rtc; return true; }
  if (lower == "web_media") { *out = DomainId::Media; return true; }
  if (lower == "web_canvas") { *out = DomainId::Canvas; return true; }
  if (lower == "web_styling" || lower == "css") { *out = DomainId::Styling; return true; }
  if (lower == "web_geometry" || lower == "layout") { *out = DomainId::Geometry; return true; }
  if (lower == "fonts") { *out = DomainId::FontLoading; return true; }
  if (lower == "web_indexeddb" || lower == "idb") { *out = DomainId::IndexedDB; return true; }
  if (lower == "web_workers") { *out = DomainId::Workers; return true; }
  if (lower == "web_service_worker" || lower == "sw") { *out = DomainId::ServiceWorker; return true; }
  if (lower == "web_speech") { *out = DomainId::Speech; return true; }
  if (lower == "web_midi") { *out = DomainId::Midi; return true; }
  if (lower == "web_gamepad") { *out = DomainId::Gamepad; return true; }
  if (lower == "web_locks") { *out = DomainId::Locks; return true; }
  if (lower == "web_wake_lock" || lower == "wakelock") { *out = DomainId::WakeLock; return true; }
  if (lower == "web_permissions") { *out = DomainId::Permissions; return true; }
  if (lower == "web_geolocation") { *out = DomainId::Geolocation; return true; }
  if (lower == "web_clipboard") { *out = DomainId::Clipboard; return true; }
  if (lower == "web_credentials") { *out = DomainId::Credentials; return true; }
  if (lower == "web_broadcast") { *out = DomainId::Broadcast; return true; }
  if (lower == "web_messaging") { *out = DomainId::Messaging; return true; }
  if (lower == "web_animation" || lower == "animations") { *out = DomainId::Animation; return true; }
  if (lower == "web_trusted_types" || lower == "trusted") { *out = DomainId::TrustedTypes; return true; }
  if (lower == "web_security" || lower == "csp") { *out = DomainId::Security; return true; }
  if (lower == "web_observers") { *out = DomainId::Observers; return true; }
  if (lower == "web_crypto") { *out = DomainId::Crypto; return true; }
  for (size_t i = 0; i < std::size(kDomainNames); ++i) {
    if (lower == kDomainNames[i]) {
      *out = DomainId(i);
      return true;
    }
  }
  return false;
}

bool ApplyPreset(std::string_view preset, CapabilityProfile* out) {
  const std::string lower = LowerAscii(preset);
  *out = CapabilityProfile{};
  if (lower.empty() || lower == "full" || lower == "default") {
    out->name = "full";
    out->domains.fill(DomainMode::Full);
    return true;
  }
  if (lower == "lazy") {
    out->name = "lazy";
    out->domains.fill(DomainMode::Full);
    for (DomainId id : kLazyDefaultDomains) {
      out->SetMode(id, DomainMode::Lazy);
    }
    return true;
  }
  if (lower == "balanced" || lower == "automation") {
    out->name = "balanced";
    out->domains.fill(DomainMode::Full);
    for (DomainId id : kBalancedOffDomains) {
      out->SetMode(id, DomainMode::Off);
    }
    return true;
  }
  if (lower == "cobalt" || lower == "minimal") {
    out->name = "cobalt";
    out->domains.fill(DomainMode::Off);
    for (DomainId id : kCobaltKeepDomains) {
      out->SetMode(id, DomainMode::Full);
    }
    out->blockStylesheets = true;
    out->blockImages = true;
    out->blockFonts = true;
    out->blockMedia = true;
    out->skipPrototypeOrdering = true;
    return true;
  }
  return false;
}

bool ParseCapabilityProfile(const std::string& spec, CapabilityProfile* out, std::string* error) {
  if (spec.empty()) {
    *out = CapabilityProfile{};
    return true;
  }
  // Plain preset name (e.g., "full", "lazy", "balanced", "cobalt")
  size_t first = 0;
  while (first < spec.size() && std::isspace(static_cast<unsigned char>(spec[first]))) ++first;
  if (first >= spec.size()) {
    *out = CapabilityProfile{};
    return true;
  }
  if (spec[first] != '{') {
    std::string trimmed = spec.substr(first);
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
    if (!ApplyPreset(trimmed, out)) {
      if (error) *error = "Unknown capability profile preset: " + trimmed;
      return false;
    }
    return true;
  }

  // JSON object specification.
  // First pass: check for "preset" so domain/resource overrides apply on top of it.
  *out = CapabilityProfile{};
  {
    JsonReader scan(spec);
    if (!scan.Consume('{')) {
      if (error) *error = "Capability profile JSON must be an object";
      return false;
    }
    if (!scan.Consume('}')) {
      while (true) {
        std::string key;
        if (!scan.ReadString(&key) || !scan.Consume(':')) {
          if (error) *error = "Invalid JSON in capability profile";
          return false;
        }
        if (key == "preset" || key == "profile") {
          std::string preset;
          if (!scan.ReadString(&preset) || !ApplyPreset(preset, out)) {
            if (error) *error = "Unknown capability profile preset: " + preset;
            return false;
          }
        } else {
          if (!scan.SkipValue()) {
            if (error) *error = "Invalid JSON value in capability profile";
            return false;
          }
        }
        if (scan.Consume('}')) break;
        if (!scan.Consume(',')) {
          if (error) *error = "Expected ',' or '}' in capability profile JSON";
          return false;
        }
      }
    }
  }

  // Second pass: apply explicit overrides.
  JsonReader reader(spec);
  if (!reader.Consume('{')) return false;
  if (reader.Consume('}')) return true;
  while (true) {
    std::string key;
    if (!reader.ReadString(&key) || !reader.Consume(':')) {
      if (error) *error = "Invalid JSON key in capability profile";
      return false;
    }
    if (key == "preset" || key == "profile") {
      std::string ignored;
      if (!reader.ReadString(&ignored)) return false;
    } else if (key == "domains" || key == "capabilities") {
      if (!reader.Consume('{')) {
        if (error) *error = "domains must be a JSON object";
        return false;
      }
      if (!reader.Consume('}')) {
        while (true) {
          std::string dname;
          if (!reader.ReadString(&dname) || !reader.Consume(':')) {
            if (error) *error = "Invalid domain entry";
            return false;
          }
          DomainId id{};
          if (!ParseDomainName(dname, &id)) {
            if (error) *error = "Unknown capability domain: " + dname;
            return false;
          }
          char next = reader.Peek();
          if (next == 't' || next == 'f') {
            bool on = false;
            if (!reader.ReadBool(&on)) return false;
            out->SetMode(id, on ? DomainMode::Full : DomainMode::Off);
          } else if (next == '"') {
            std::string modeStr;
            if (!reader.ReadString(&modeStr)) return false;
            const std::string lower = LowerAscii(modeStr);
            if (lower == "off" || lower == "none" || lower == "false") out->SetMode(id, DomainMode::Off);
            else if (lower == "lazy") out->SetMode(id, DomainMode::Lazy);
            else if (lower == "full" || lower == "on" || lower == "true") out->SetMode(id, DomainMode::Full);
            else {
              if (error) *error = "Invalid domain mode: " + modeStr;
              return false;
            }
          } else {
            if (error) *error = "Domain mode must be bool or 'off'|'lazy'|'full'";
            return false;
          }
          if (reader.Consume('}')) break;
          if (!reader.Consume(',')) return false;
        }
      }
    } else if (key == "block_resources") {
      std::vector<std::string> items;
      if (!reader.ReadStringArray(&items)) {
        if (error) *error = "block_resources must be a string array";
        return false;
      }
      // Explicit block_resources replaces preset defaults.
      out->blockStylesheets = out->blockImages = out->blockFonts =
          out->blockMedia = out->blockIframes = out->blockScripts = false;
      for (const auto& item : items) {
        const std::string lower = LowerAscii(item);
        if (lower == "stylesheet" || lower == "stylesheets" || lower == "css") out->blockStylesheets = true;
        else if (lower == "image" || lower == "images" || lower == "img") out->blockImages = true;
        else if (lower == "font" || lower == "fonts") out->blockFonts = true;
        else if (lower == "media" || lower == "audio" || lower == "video") out->blockMedia = true;
        else if (lower == "iframe" || lower == "iframes" || lower == "subdocument") out->blockIframes = true;
        else if (lower == "script" || lower == "scripts") out->blockScripts = true;
        else {
          if (error) *error = "Unknown block_resources category: " + item;
          return false;
        }
      }
    } else if (key == "block_urls") {
      out->blockUrls.clear();
      if (!reader.ReadStringArray(&out->blockUrls)) {
        if (error) *error = "block_urls must be a string array";
        return false;
      }
    } else if (key == "allow_urls") {
      out->allowUrls.clear();
      if (!reader.ReadStringArray(&out->allowUrls)) {
        if (error) *error = "allow_urls must be a string array";
        return false;
      }
    } else if (key == "allow_only") {
      if (!reader.ReadBool(&out->allowOnly)) {
        if (error) *error = "allow_only must be a boolean";
        return false;
      }
    } else if (key == "skip_prototype_ordering") {
      if (!reader.ReadBool(&out->skipPrototypeOrdering)) {
        if (error) *error = "skip_prototype_ordering must be a boolean";
        return false;
      }
    } else if (key == "max_heap_mb") {
      if (!reader.ReadUint(&out->maxHeapMB)) {
        if (error) *error = "max_heap_mb must be a nonnegative integer";
        return false;
      }
    } else {
      if (!reader.SkipValue()) {
        if (error) *error = "Invalid field in capability profile: " + key;
        return false;
      }
    }
    if (reader.Consume('}')) break;
    if (!reader.Consume(',')) {
      if (error) *error = "Expected ',' or '}' in capability profile JSON";
      return false;
    }
  }
  return true;
}

const CapabilityProfile& CurrentCapabilities() {
  return gCurrentCapabilities ? *gCurrentCapabilities : DefaultProfile();
}

void SetCurrentCapabilities(const CapabilityProfile* profile) {
  gCurrentCapabilities = profile;
}

ScopedCapabilities::ScopedCapabilities(const CapabilityProfile& profile)
    : previous_(gCurrentCapabilities) {
  gCurrentCapabilities = &profile;
}

ScopedCapabilities::~ScopedCapabilities() {
  gCurrentCapabilities = previous_;
}

void ResetSessionDomainUsage() { gMaterializedDomains = 0; }
void MarkDomainMaterialized(DomainId id) { gMaterializedDomains |= (1u << unsigned(id)); }
uint32_t SessionMaterializedDomains() { return gMaterializedDomains; }

}  // namespace ruyijs
