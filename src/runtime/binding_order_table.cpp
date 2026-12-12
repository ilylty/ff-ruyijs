// Prototype own-key order of every installed WebIDL interface, by the donor's
// generated bindings (tools/binding_order.py -> firefox_binding_order.h). Runs once
// per realm after its owners installed; owners keep defining their members, this
// pass only re-defines them, unchanged, in Firefox's order (docs/owners/TOP_LEVEL.md).
#include "runtime/binding_order.h"
#include "firefox_binding_order.h"
#include "jsapi.h"
#include "jsfriendapi.h"
#include "js/GCAPI.h"
#include "js/PropertyAndElement.h"
#include "js/PropertyDescriptor.h"
#include "js/String.h"
#include "js/Symbol.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ruyijs {
namespace {
constexpr size_t kNotFound = static_cast<size_t>(-1);
constexpr size_t kNumBindingOrders = std::size(kBindingOrders);
constexpr size_t kLinearMemberLimit = 16;

// kBindingOrders is emitted in sorted ASCII order by tools/binding_order.py, so
// binary search needs zero startup allocation and zero synchronization.
size_t LookupEntryIndex(std::string_view name) {
  const BindingOrderEntry* begin = kBindingOrders;
  const BindingOrderEntry* end = kBindingOrders + kNumBindingOrders;
  const BindingOrderEntry* it = std::lower_bound(
      begin, end, name,
      [](const BindingOrderEntry& entry, std::string_view target) {
        return std::string_view(entry.name) < target;
      });
  if (it != end && std::string_view(it->name) == name) {
    return static_cast<size_t>(it - begin);
  }
  return kNotFound;
}

struct LazyPosMap {
  std::once_flag once;
  std::unordered_map<std::string_view, size_t> map;
};

size_t LookupMemberPosition(size_t entryIdx, std::string_view member) {
  const BindingOrderEntry& entry = kBindingOrders[entryIdx];
  if (entry.count <= kLinearMemberLimit) {
    for (size_t i = 0; i < entry.count; ++i) {
      if (member == entry.members[i]) return i;
    }
    return kNotFound;
  }
  static std::array<LazyPosMap, kNumBindingOrders> maps;
  LazyPosMap& slot = maps[entryIdx];
  std::call_once(slot.once, [&] {
    slot.map.reserve(entry.count * 2);
    for (size_t i = 0; i < entry.count; ++i) {
      slot.map.emplace(entry.members[i], i);
    }
  });
  auto found = slot.map.find(member);
  return found == slot.map.end() ? kNotFound : found->second;
}

struct KeyRank {
  uint32_t bucket;
  uint32_t tie;
  uint32_t origIdx;
};

// WebIDL constants are read-only and permanent; owners define the prototype copy
// configurable so this pass can place it after the operations and attributes.
bool SealConstants(JSContext* cx, JS::HandleObject prototype, const BindingOrderEntry& entry) {
  if (!entry.constants) return true;
  JS::Rooted<mozilla::Maybe<JS::PropertyDescriptor>> desc(cx);
  JS::RootedValue value(cx);
  for (size_t i = entry.constants; i < entry.count; ++i) {
    if (!JS_GetOwnPropertyDescriptor(cx, prototype, entry.members[i], &desc)) return false;
    if (desc.isNothing() || !desc->configurable() || !desc->hasValue()) continue;
    value = desc->value();
    if (!JS_DefineProperty(cx, prototype, entry.members[i], value,
                           JSPROP_ENUMERATE | JSPROP_READONLY | JSPROP_PERMANENT)) return false;
  }
  return true;
}

// Single-pass order check + rank extraction: fetches own keys once and skips
// any allocation or reordering when members already follow the donor table.
bool OrderPrototypeEntry(JSContext* cx, JS::HandleObject target, size_t entryIdx) {
  const BindingOrderEntry& entry = kBindingOrders[entryIdx];
  JS::RootedIdVector keys(cx);
  if (!js::GetPropertyKeys(cx, target, JSITER_OWNONLY | JSITER_HIDDEN | JSITER_SYMBOLS, &keys)) {
    return false;
  }
  const size_t nkeys = keys.length();
  if (nkeys > 0) {
    constexpr size_t kStackCap = 64;
    KeyRank stackRanks[kStackCap];
    std::vector<KeyRank> heapRanks;
    KeyRank* ranks = stackRanks;
    if (nkeys > kStackCap) {
      heapRanks.resize(nkeys);
      ranks = heapRanks.data();
    }

    bool ordered = true;
    size_t next = 0;
    char stackBuf[160];
    std::string heapBuf;
    for (size_t i = 0; i < nkeys; ++i) {
      const bool isSym = keys[i].isSymbol();
      bool valid = false;
      std::string_view view;
      JSString* rawStr = nullptr;
      if (keys[i].isString()) {
        rawStr = keys[i].toString();
      } else if (isSym) {
        rawStr = JS::GetSymbolDescription(cx, JS::RootedSymbol(cx, keys[i].toSymbol()));
      }
      if (rawStr) {
        JSLinearString* linear = JS_EnsureLinearString(cx, rawStr);
        if (!linear) return false;
        if (JS::LinearStringHasLatin1Chars(linear)) {
          JS::AutoCheckCannotGC nogc;
          const size_t len = JS::GetStringLength(rawStr);
          const char* chars = reinterpret_cast<const char*>(JS::GetLatin1LinearStringChars(nogc, linear));
          if (!isSym) {
            view = std::string_view(chars, len);
            valid = true;
          } else if (len >= 7 && std::memcmp(chars, "Symbol.", 7) == 0) {
            const size_t outLen = 2 + (len - 7);
            if (outLen <= sizeof(stackBuf)) {
              stackBuf[0] = '@';
              stackBuf[1] = '@';
              std::memcpy(stackBuf + 2, chars + 7, len - 7);
              view = std::string_view(stackBuf, outLen);
            } else {
              heapBuf.assign("@@", 2);
              heapBuf.append(chars + 7, len - 7);
              view = heapBuf;
            }
            valid = true;
          }
        } else {
          JS::UniqueChars raw = JS_EncodeStringToUTF8(cx, JS::RootedString(cx, rawStr));
          if (!raw) return false;
          heapBuf = raw.get();
          if (!isSym) {
            view = heapBuf;
            valid = true;
          } else if (heapBuf.rfind("Symbol.", 0) == 0) {
            heapBuf = "@@" + heapBuf.substr(7);
            view = heapBuf;
            valid = true;
          }
        }
      }

      const size_t pos = valid ? LookupMemberPosition(entryIdx, view) : kNotFound;
      if (pos != kNotFound) {
        if (pos < next) {
          ordered = false;
        } else {
          next = pos + 1;
        }
        ranks[i] = {0u, static_cast<uint32_t>(pos), static_cast<uint32_t>(i)};
      } else if (!isSym) {
        const uint32_t bucket = (valid && view == "constructor") ? 2u : 1u;
        ranks[i] = {bucket, static_cast<uint32_t>(i), static_cast<uint32_t>(i)};
      } else {
        ranks[i] = {3u, static_cast<uint32_t>(i), static_cast<uint32_t>(i)};
      }
    }

    if (!ordered) {
      std::sort(ranks, ranks + nkeys, [](const KeyRank& a, const KeyRank& b) {
        return a.bucket != b.bucket ? a.bucket < b.bucket : a.tie < b.tie;
      });
      size_t stackDesired[kStackCap];
      std::vector<size_t> heapDesired;
      size_t* desired = stackDesired;
      if (nkeys > kStackCap) {
        heapDesired.resize(nkeys);
        desired = heapDesired.data();
      }
      for (size_t i = 0; i < nkeys; ++i) {
        desired[i] = ranks[i].origIdx;
      }
      if (!ApplyOwnKeyOrder(cx, target, keys, desired, nkeys)) return false;
    }
  }
  return SealConstants(cx, target, entry);
}
}  // namespace

bool OrderInterfacePrototype(JSContext* cx, JS::HandleObject prototype, const char* ifaceName) {
  if (!prototype || !ifaceName) return true;
  const size_t entryIdx = LookupEntryIndex(ifaceName);
  if (entryIdx == kNotFound) return true;
  JSAutoRealm realm(cx, prototype);
  return OrderPrototypeEntry(cx, prototype, entryIdx);
}

bool OrderInterfacePrototypes(JSContext* cx, JS::HandleObject global) {
  // Every read and re-definition runs in the global's realm (see OrderOwnKeys):
  // the main page is ordered from the controller realm by runtime.cpp.
  JSAutoRealm realm(cx, global);
  JS::RootedIdVector names(cx);
  if (!js::GetPropertyKeys(cx, global, JSITER_OWNONLY | JSITER_HIDDEN, &names)) return false;
  JS::RootedString protoStr(cx, JS_AtomizeAndPinString(cx, "prototype"));
  if (!protoStr) return false;
  JS::RootedId protoId(cx, JS::PropertyKey::fromPinnedString(protoStr));
  JS::RootedValue prototype(cx);
  JS::Rooted<mozilla::Maybe<JS::PropertyDescriptor>> desc(cx);
  JS::RootedId id(cx);
  for (size_t i = 0; i < names.length(); ++i) {
    if (!names[i].isString()) continue;
    JSString* name = names[i].toString();
    JSLinearString* linear = JS_EnsureLinearString(cx, name);
    if (!linear) return false;
    size_t entryIdx = kNotFound;
    if (JS::LinearStringHasLatin1Chars(linear)) {
      JS::AutoCheckCannotGC nogc;
      const char* chars = reinterpret_cast<const char*>(JS::GetLatin1LinearStringChars(nogc, linear));
      entryIdx = LookupEntryIndex(std::string_view(chars, JS::GetStringLength(name)));
    } else {
      JS::UniqueChars text = JS_EncodeStringToUTF8(cx, JS::RootedString(cx, name));
      if (!text) return false;
      entryIdx = LookupEntryIndex(text.get());
    }
    if (entryIdx == kNotFound) continue;
    id = names[i];
    if (!JS_GetOwnPropertyDescriptorById(cx, global, id, &desc)) return false;
    if (desc.isNothing() || !desc->hasValue() || !desc->value().isObject()) continue;
    JS::RootedObject constructor(cx, &desc->value().toObject());
    if (!JS_ObjectIsFunction(constructor)) continue;
    if (!JS_GetPropertyById(cx, constructor, protoId, &prototype)) return false;
    if (!prototype.isObject()) continue;
    JS::RootedObject target(cx, &prototype.toObject());
    if (!OrderPrototypeEntry(cx, target, entryIdx)) return false;
  }
  return true;
}
}  // namespace ruyijs
