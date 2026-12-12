#include "web_graphics/sanitize.h"

#include <mutex>
#include <regex>
#include <string>
#include <unordered_map>

#include "web_graphics/sanitize_internal.h"

namespace ruyijs::web_graphics {
namespace {

using sanitize_detail::Contains;

// The donor answers these two generic cases before the vendor tables, then
// walks the two halves of the device table in order.
bool Device(const std::string& text, std::string* out) {
  if (text.find("llvmpipe") == 0) {
    *out = "llvmpipe";
    return true;
  }
  if (text.find("Apple") == 0) {
    *out = "Apple M1";
    return true;
  }
  return ReplaceDesktopDevice(text, out) || ReplaceMobileDevice(text, out);
}

// Fast exact match for: "ANGLE [(]([^,]*), ([^,]*)( Direct3D[^,]*)(, .*)?[)]"
bool MatchAngleDirect3D(const std::string& s, std::string* g1, std::string* g2, std::string* g3) {
  if (s.size() < 18 || s.compare(0, 7, "ANGLE (") != 0 || s.back() != ')') return false;
  const size_t comma1 = s.find(", ", 7);
  if (comma1 == std::string::npos) return false;
  if (s.find(',', 7) < comma1) return false;
  const size_t devStart = comma1 + 2;
  const size_t d3dPos = s.find(" Direct3D", devStart);
  if (d3dPos == std::string::npos) return false;
  if (s.find(',', devStart) < d3dPos) return false;
  const size_t bodyEnd = s.size() - 1;
  const size_t afterD3dComma = s.find(',', d3dPos);
  size_t d3dEnd = bodyEnd;
  if (afterD3dComma != std::string::npos && afterD3dComma < bodyEnd) {
    if (afterD3dComma + 1 >= bodyEnd || s[afterD3dComma + 1] != ' ') return false;
    d3dEnd = afterD3dComma;
  }
  *g1 = s.substr(7, comma1 - 7);
  *g2 = s.substr(devStart, d3dPos - devStart);
  *g3 = s.substr(d3dPos, d3dEnd - d3dPos);
  return true;
}

std::string SanitizeRendererUncached(const std::string& raw_renderer) {
  const char* GENERIC_RENDERER = "Generic Renderer";
  std::smatch match;
  std::string device;

  // The donor pattern ends with ", .*[)]" because a real ANGLE D3D11 string
  // carries the trailing driver field ("..., D3D11-27.20.1020.2002"). The
  // imported GlParameters snapshot stores only the device part, so the trailing
  // field is optional here; every other group matches the donor exactly (D36).
  if (raw_renderer.rfind("ANGLE (", 0) == 0) {
    std::string g1, g2, g3;
    if (MatchAngleDirect3D(raw_renderer, &g1, &g2, &g3)) {
      const bool known = Device(g2, &device);
      return "ANGLE (" + g1 + ", " + (known ? device : GENERIC_RENDERER) +
             g3 + "), or similar";
    }
    if (Contains(raw_renderer, " on Vulkan ")) {
      static const std::regex kReAngleVulkan(
          "ANGLE [(]+(.*)[)]( on Vulkan) [0-9\\.]*[)]*");
      if (std::regex_match(raw_renderer, match, kReAngleVulkan)) {
        const bool known = Device(match.str(1), &device);
        return "ANGLE (" + (known ? device : GENERIC_RENDERER) + ")" + match.str(2) +
               ", or similar";
      }
    }
    if (Contains(raw_renderer, "ANGLE Metal Renderer: ")) {
      static const std::regex kReAngleMetal(
          "ANGLE [(]([^,]*), ANGLE Metal Renderer: ([^,]*), Version .*[)]");
      if (std::regex_match(raw_renderer, match, kReAngleMetal)) {
        const bool known = Device(match.str(2), &device);
        return "ANGLE (" + match.str(1) + ", ANGLE Metal Renderer: " +
               (known ? device : GENERIC_RENDERER) + "), or similar";
      }
    }
  }
  if (Contains(raw_renderer, "ANGLE")) return GENERIC_RENDERER;

  if (Contains(raw_renderer, " OpenGL Engine")) {
    static const std::regex kReOpenglEngine("(.*) OpenGL Engine");
    if (std::regex_match(raw_renderer, match, kReOpenglEngine)) {
      if (!Device(match.str(1), &device)) return GENERIC_RENDERER;
      return device + ", or similar";
    }
  }
  if (Contains(raw_renderer, "/SSE2")) {
    static const std::regex kRePcieSse2("(.*)(/PCIe?/SSE2)");
    if (std::regex_match(raw_renderer, match, kRePcieSse2)) {
      if (!Device(match.str(1), &device)) return GENERIC_RENDERER;
      return device + ", or similar";
    }
  }
  if (Contains(raw_renderer, " (")) {
    static const std::regex kReStandard("(.*)( [(].*[)])");
    if (std::regex_match(raw_renderer, match, kReStandard)) {
      if (!Device(match.str(1), &device)) return GENERIC_RENDERER;
      return device + ", or similar";
    }
  }
  if (!Device(raw_renderer, &device)) return GENERIC_RENDERER;
  return device + ", or similar";
}

}  // namespace

// The donor's SanitizeRenderer: parse the driver string, replace the device
// with a representative bucket and append Firefox's ", or similar" marker. An
// ANGLE-shaped string that cannot be parsed answers "Generic Renderer", exactly
// as the donor does (and without the marker).
std::string SanitizeRenderer(const std::string& raw_renderer) {
  static std::mutex cacheMutex;
  static std::unordered_map<std::string, std::string> cache;
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto it = cache.find(raw_renderer);
    if (it != cache.end()) return it->second;
  }
  std::string result = SanitizeRendererUncached(raw_renderer);
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    if (cache.size() < 256) cache.emplace(raw_renderer, result);
  }
  return result;
}

// The donor's SanitizeVendor: fold a raw vendor string into its bucket.
std::string SanitizeVendor(const std::string& raw_vendor) {
  if (Contains(raw_vendor, "NVIDIA")) return "NVIDIA Corporation";
  if (Contains(raw_vendor, "Intel")) return "Intel";
  if (Contains(raw_vendor, "AMD") || Contains(raw_vendor, "ATI") ||
      Contains(raw_vendor, "Advanced Micro Devices"))
    return "AMD";
  if (Contains(raw_vendor, "Qualcomm")) return "Qualcomm";
  if (Contains(raw_vendor, "ARM")) return "ARM";
  if (Contains(raw_vendor, "Apple")) return "Apple";
  if (Contains(raw_vendor, "Samsung")) return "Samsung";
  if (Contains(raw_vendor, "Mesa") || Contains(raw_vendor, "X.Org")) return "Mesa";
  if (Contains(raw_vendor, "Microsoft")) return "Microsoft";
  if (Contains(raw_vendor, "VMware")) return "VMware";
  if (Contains(raw_vendor, "Google")) return "Google";
  return "Other";
}

}  // namespace ruyijs::web_graphics
