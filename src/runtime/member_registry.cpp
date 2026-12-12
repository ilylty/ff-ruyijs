#include "runtime/member_registry.h"
#include "runtime/cf_access_log.h"
#include "runtime/standalone_trace.h"

#include <mutex>
#include <string>
#include <unordered_map>

namespace ruyijs {
namespace {

struct Entry {
  std::string iface;
  std::string name;
  std::string kind;
};

struct Registry {
  std::mutex mutex;
  std::unordered_map<const JSObject*, Entry> table;
};

Registry& GlobalRegistry() {
  static Registry registry;
  return registry;
}

inline bool RegistryActive() {
  return cf_log::trace_handle() != nullptr || trace::Enabled();
}

}  // namespace

void RegisterMemberName(const JSObject* member, const char* iface, const char* name,
                        const char* kind) {
  if (!member || !RegistryActive()) {
    return;
  }
  auto& reg = GlobalRegistry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  reg.table[member] = Entry{iface ? iface : "", name ? name : "",
                            kind ? kind : "call"};
}

bool LookupMemberName(const JSObject* member, const char** iface, const char** name,
                      const char** kind) {
  if (!member || !RegistryActive()) {
    return false;
  }
  auto& reg = GlobalRegistry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  const auto found = reg.table.find(member);
  if (found == reg.table.end()) {
    return false;
  }
  *iface = found->second.iface.c_str();
  *name = found->second.name.c_str();
  *kind = found->second.kind.c_str();
  return true;
}

}  // namespace ruyijs
