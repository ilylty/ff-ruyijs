#include "runtime/binding_order.h"
#include "jsapi.h"
#include "jsfriendapi.h"
#include "js/GCAPI.h"
#include "js/GCVector.h"
#include "js/PropertyAndElement.h"
#include "js/PropertyDescriptor.h"
#include "js/String.h"
#include "js/Symbol.h"
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ruyijs {
namespace {
struct LabelSpan {
  size_t offset = 0;
  size_t length = 0;
  bool valid = false;
};

bool AppendKeyLabel(JSContext* cx, JS::HandleId id, std::string* arena, LabelSpan* out) {
  out->valid = false;
  out->offset = arena->size();
  out->length = 0;
  if (id.isSymbol()) {
    JSString* desc = JS::GetSymbolDescription(cx, JS::RootedSymbol(cx, id.toSymbol()));
    if (!desc) return true;
    JSLinearString* linear = JS_EnsureLinearString(cx, desc);
    if (!linear) return false;
    if (JS::LinearStringHasLatin1Chars(linear)) {
      JS::AutoCheckCannotGC nogc;
      const size_t len = JS::GetStringLength(desc);
      const char* chars = reinterpret_cast<const char*>(JS::GetLatin1LinearStringChars(nogc, linear));
      if (len < 7 || std::memcmp(chars, "Symbol.", 7) != 0) return true;
      arena->append("@@", 2);
      arena->append(chars + 7, len - 7);
    } else {
      JS::UniqueChars utf8 = JS_EncodeStringToUTF8(cx, JS::RootedString(cx, desc));
      if (!utf8) return false;
      const char* raw = utf8.get();
      if (std::strncmp(raw, "Symbol.", 7) != 0) return true;
      arena->append("@@", 2);
      arena->append(raw + 7);
    }
    out->length = arena->size() - out->offset;
    out->valid = true;
    return true;
  }
  if (!id.isString()) return true;
  JSString* str = id.toString();
  JSLinearString* linear = JS_EnsureLinearString(cx, str);
  if (!linear) return false;
  if (JS::LinearStringHasLatin1Chars(linear)) {
    JS::AutoCheckCannotGC nogc;
    const auto* chars = JS::GetLatin1LinearStringChars(nogc, linear);
    arena->append(reinterpret_cast<const char*>(chars), JS::GetStringLength(str));
  } else {
    JS::UniqueChars utf8 = JS_EncodeStringToUTF8(cx, JS::RootedString(cx, str));
    if (!utf8) return false;
    arena->append(utf8.get());
  }
  out->length = arena->size() - out->offset;
  out->valid = true;
  return true;
}
}  // namespace

bool ApplyOwnKeyOrder(JSContext* cx, JS::HandleObject target,
                      JS::HandleIdVector keys, const size_t* desired, size_t nkeys) {
  if (nkeys == 0) return true;
  // Inspect configurability once, caching every configurable descriptor so we
  // do not call JS_GetOwnPropertyDescriptorById a second time during redefine.
  constexpr size_t kStackCap = 64;
  int32_t stackSlots[kStackCap];
  std::vector<int32_t> heapSlots;
  int32_t* slotOfKey = stackSlots;
  if (nkeys > kStackCap) {
    heapSlots.resize(nkeys);
    slotOfKey = heapSlots.data();
  }

  JS::Rooted<JS::StackGCVector<JS::PropertyDescriptor>> savedDescs(cx, cx);
  if (!savedDescs.reserve(nkeys)) return false;

  intptr_t lastNonConfig = -1;
  JS::RootedId id(cx);
  JS::Rooted<mozilla::Maybe<JS::PropertyDescriptor>> desc(cx);
  for (size_t i = 0; i < nkeys; ++i) {
    id = keys[i];
    if (!JS_GetOwnPropertyDescriptorById(cx, target, id, &desc)) return false;
    if (desc.isSome() && desc->configurable()) {
      slotOfKey[i] = static_cast<int32_t>(savedDescs.length());
      if (!savedDescs.append(*desc)) return false;
    } else {
      slotOfKey[i] = -1;
      lastNonConfig = static_cast<intptr_t>(i);
    }
  }

  size_t stackDesConfig[kStackCap];
  std::vector<size_t> heapDesConfig;
  size_t* desConfig = stackDesConfig;
  if (nkeys > kStackCap) {
    heapDesConfig.resize(nkeys);
    desConfig = heapDesConfig.data();
  }
  size_t desConfigLen = 0;
  for (size_t i = 0; i < nkeys; ++i) {
    const size_t idx = desired[i];
    if (slotOfKey[idx] >= 0) desConfig[desConfigLen++] = idx;
  }

  size_t prefix = 0;
  const size_t startAfter = static_cast<size_t>(lastNonConfig + 1);
  while (prefix < desConfigLen && startAfter + prefix < nkeys &&
         desConfig[prefix] == startAfter + prefix) {
    ++prefix;
  }

  JS::Rooted<JS::PropertyDescriptor> copy(cx);
  for (size_t k = prefix; k < desConfigLen; ++k) {
    const size_t idx = desConfig[k];
    id = keys[idx];
    copy = savedDescs.get()[static_cast<size_t>(slotOfKey[idx])];
    JS::ObjectOpResult removed;
    if (!JS_DeletePropertyById(cx, target, id, removed) || !removed.ok() ||
        !JS_DefinePropertyById(cx, target, id, copy))
      return false;
  }
  return true;
}

bool OrderOwnKeys(JSContext* cx, JS::HandleObject target, const char* const* order, size_t count) {
  // Re-defining a property allocates the object's new shape (and, through
  // Watchtower's shadowed-property reshape, new shapes for its prototypes) in
  // the context's current zone. The caller may still be in the controller
  // realm, so enter the target's own realm: a shape from another zone is a
  // cross-zone edge that a per-zone GC sweeps while the object is alive.
  JSAutoRealm realm(cx, target);
  JS::RootedIdVector keys(cx);
  if (!js::GetPropertyKeys(cx, target, JSITER_OWNONLY | JSITER_HIDDEN | JSITER_SYMBOLS, &keys)) return false;
  const size_t nkeys = keys.length();
  if (nkeys == 0) return true;

  std::string arena;
  arena.reserve(nkeys * 16);
  std::vector<LabelSpan> spans(nkeys);
  JS::RootedId id(cx);
  for (size_t i = 0; i < nkeys; ++i) {
    id = keys[i];
    if (!AppendKeyLabel(cx, id, &arena, &spans[i])) return false;
  }

  std::unordered_map<std::string_view, size_t> indexByName;
  indexByName.reserve(nkeys * 2);
  for (size_t i = 0; i < nkeys; ++i) {
    if (spans[i].valid) {
      indexByName.emplace(std::string_view(arena.data() + spans[i].offset, spans[i].length), i);
    }
  }

  std::vector<uint8_t> placed(nkeys, 0);
  std::vector<size_t> desired;
  desired.reserve(nkeys);
  for (size_t n = 0; n < count; ++n) {
    auto found = indexByName.find(order[n]);
    if (found == indexByName.end() || placed[found->second]) continue;
    placed[found->second] = 1;
    desired.push_back(found->second);
  }
  size_t ctorIdx = nkeys;
  for (size_t i = 0; i < nkeys; ++i) {
    if (placed[i]) continue;
    if (keys[i].isSymbol()) continue;
    if (spans[i].valid &&
        std::string_view(arena.data() + spans[i].offset, spans[i].length) == "constructor") {
      ctorIdx = i;
      continue;
    }
    placed[i] = 1;
    desired.push_back(i);
  }
  if (ctorIdx < nkeys && !placed[ctorIdx]) {
    placed[ctorIdx] = 1;
    desired.push_back(ctorIdx);
  }
  for (size_t i = 0; i < nkeys; ++i) {
    if (placed[i]) continue;
    placed[i] = 1;
    desired.push_back(i);
  }

  return ApplyOwnKeyOrder(cx, target, keys, desired.data(), nkeys);
}
}  // namespace ruyijs
