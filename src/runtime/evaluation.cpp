#include "runtime/runtime.h"
#include "runtime/browsing_context.h"
#include "runtime/capabilities.h"
#include "runtime/lazy_domains.h"
#include "runtime/page_reference.h"
#include "runtime/exception_capture.h"
#include "runtime/page_helpers.h"
#include "execution_scheduling/realm.h"
#include "browser_environment/cross_origin.h"
#include "jsapi.h"
#include "js/CharacterEncoding.h"
#include "js/CallAndConstruct.h"
#include "js/CompilationAndEvaluation.h"
#include "js/Exception.h"
#include <cstring>
#include <string>
#include "js/GlobalObject.h"
#include "js/GCAPI.h"
#include "js/PropertyAndElement.h"
#include "js/String.h"
#include "jsapi.h"
#include "js/Initialization.h"
#include "js/Object.h"
#include "js/Realm.h"
#include "js/RealmOptions.h"
#include "js/SourceText.h"
#include "js/StableStringChars.h"
#include "js/Proxy.h"
#include "js/Wrapper.h"
#include "js/friend/WindowProxy.h"

namespace ruyijs {
namespace {
PageFrames* FramesOf(JSObject* page) {
  const JS::Value value = JS::GetReservedSlot(page, JSCLASS_GLOBAL_SLOT_COUNT + unsigned(PageReference::Frames));
  return value.isUndefined() ? nullptr : static_cast<PageFrames*>(value.toPrivate());
}
// Window indexed properties: the standard-class lazy resolution first, then an
// array index below the child count resolves to that child's WindowProxy
// (enumerable, configurable, read-only, like the donor's WindowProxy).
bool PageResolve(JSContext* cx, JS::HandleObject page, JS::HandleId id, bool* resolved) {
  if (!JS_ResolveStandardClass(cx, page, id, resolved)) return false;
  if (*resolved) return true;
  if (id.isString()) {
    BrowsingContext* ctx = GetPageContext(page);
    if (ctx && ctx->postFinish && CurrentCapabilities().AnyLazy()) {
      JSString* s = id.toString();
      if (JS::StringHasLatin1Chars(s)) {
        DomainId dom{};
        bool matched = false;
        bool secureOnly = false;
        {
          JSLinearString* lin = JS_ASSERT_STRING_IS_LINEAR(s);
          JS::AutoCheckCannotGC nogc;
          const char* chars =
              reinterpret_cast<const char*>(JS::GetLatin1LinearStringChars(nogc, lin));
          std::string_view sv(chars, JS::GetStringLength(s));
          matched = LookupLazyGlobalDomain(sv, &dom);
          if (matched) secureOnly = IsLazyGlobalSecureOnly(dom, sv);
        }
        if (matched && CurrentCapabilities().Lazy(dom) && !ctx->DomainInstalled(dom)) {
          if (secureOnly) {
            JS::RootedValue sec(cx);
            if (!JS_GetProperty(cx, page, "isSecureContext", &sec)) return false;
            if (!sec.isTrue()) {
              *resolved = false;
              return true;
            }
          }
          if (!ctx->EnsureDomain(dom)) return false;
          bool has = false;
          if (!JS_HasOwnPropertyById(cx, page, id, &has)) return false;
          *resolved = has;
          return true;
        }
      }
    }
    return true;
  }
  if (!id.isInt() || id.toInt() < 0) return true;
  PageFrames* frames = FramesOf(page);
  const size_t index = size_t(id.toInt());
  if (!frames || !frames->count || index >= frames->count(frames->context)) return true;
  JS::RootedValue child(cx);
  if (!frames->at(frames->context, index, &child)) return false;
  if (child.isUndefined()) return true;
  if (!JS_WrapValue(cx, &child) || !JS_DefinePropertyById(cx, page, id, child, JSPROP_ENUMERATE | JSPROP_READONLY))
    return false;
  frames->resolved = std::max(frames->resolved, index + 1);
  *resolved = true;
  return true;
}
bool PageMayResolve(const JSAtomState& names, jsid id, JSObject* maybe) {
  if (id.isInt() || JS_MayResolveStandardClass(names, id, maybe)) return true;
  if (id.isString() && CurrentCapabilities().AnyLazy()) {
    JSString* s = id.toString();
    if (JS::StringHasLatin1Chars(s)) {
      JSLinearString* lin = JS_ASSERT_STRING_IS_LINEAR(s);
      JS::AutoCheckCannotGC nogc;
      const char* chars =
          reinterpret_cast<const char*>(JS::GetLatin1LinearStringChars(nogc, lin));
      DomainId dom{};
      if (LookupLazyGlobalDomain(std::string_view(chars, JS::GetStringLength(s)), &dom)) {
        return CurrentCapabilities().Lazy(dom);
      }
    }
  }
  return false;
}
// Own keys list the child indices first (Firefox: indexed properties precede
// the named ones), then the standard classes.
// ruyitrace (Firefox 151) resolves standard classes lazily; its
// Object.getOwnPropertyNames(window) head is the std-class table order.
// ruyijs (159) calls InitRealmStandardClasses, so all std classes are already
// resolved and the native enumeration would put Function/Object/eval/... first.
// Append the rt head here: newEnumerate results are deduplicated against the
// native enumeration, so these names keep their position. DOM properties after
// the std block still follow their own installation order (known limit).
static const char* const kRtOwnKeysHead[] = {
    "undefined", "Boolean", "JSON", "Date", "Math", "RegExp",
    "InternalError", "AggregateError"};

bool PageEnumerate(JSContext* cx, JS::HandleObject page, JS::MutableHandleIdVector properties, bool enumerableOnly) {
  if (!enumerableOnly) {
    for (const char* name : kRtOwnKeysHead) {
      JS::RootedString atom(cx, JS_AtomizeAndPinString(cx, name));
      if (!atom || !properties.append(JS::PropertyKey::fromPinnedString(atom)))
        return false;
    }
  }
  if (PageFrames* frames = FramesOf(page); frames && frames->count) {
    const size_t count = frames->count(frames->context);
    // Resolving each index defines it as an own property, which the native
    // enumeration then lists.
    JS::RootedId index(cx);
    for (size_t i = 0; i < count; ++i) {
      bool found = false;
      index = JS::PropertyKey::Int(int32_t(i));
      if (!JS_HasOwnPropertyById(cx, page, index, &found)) return false;
    }
  }
  if (!JS_NewEnumerateStandardClasses(cx, page, properties, enumerableOnly)) return false;
  if (BrowsingContext* ctx = GetPageContext(page);
      ctx && ctx->postFinish && !ctx->lazyEnumerateGuard && CurrentCapabilities().AnyLazy()) {
    if (!AppendLazyEnumeratedGlobals(cx, *ctx, page, properties, enumerableOnly)) return false;
  }
  return true;
}
const JSClassOps kPageOps = {nullptr, nullptr, nullptr, PageEnumerate, PageResolve, PageMayResolve,
                             nullptr, nullptr, nullptr, JS_GlobalObjectTraceHook};

// The page global is exposed to script through an opaque Proxy (WindowProxy).
// Keep it in its own handler family so CheckedUnwrapStatic does not unwrap it:
// structuredClone would otherwise see the bare global instead of a Window.
// Native DOM brand checks unwrap via UnwrapPageProxy (page_helpers.h).
static const char kPageWindowProxyFamily = 0;
class PageWindowProxyHandler final : public js::ForwardingProxyHandler {
 public:
  constexpr PageWindowProxyHandler()
      : js::ForwardingProxyHandler(&kPageWindowProxyFamily) {}
};
static const PageWindowProxyHandler kPageWindowProxyHandler;

static JSObject* NewPageWindowProxy(JSContext* cx, JS::HandleObject global) {
  JSAutoRealm realm(cx, global);
  js::WrapperOptions options;
  // no-trace build: vm/RuyijsWindowProxy.h is not compiled, so the page window
  // keeps the stock Wrapper class instead of the instrumented subclass.
  JSObject* proxy = js::Wrapper::New(cx, global, &js::Wrapper::singleton, options);
  return proxy;
}
}  // namespace
static const JSClass kPageClass = {"ruyijsPage", JSCLASS_GLOBAL_FLAGS_WITH_SLOTS(unsigned(PageReference::Count)),
                                   &kPageOps};
void SetPageFrames(JS::HandleObject page, PageFrames* frames) {
  if (!page || JS::GetClass(page) != &kPageClass) return;
  JS::SetReservedSlot(page, JSCLASS_GLOBAL_SLOT_COUNT + unsigned(PageReference::Frames),
                      frames ? JS::PrivateValue(frames) : JS::UndefinedValue());
}
void SetPageContext(JS::HandleObject page, BrowsingContext* context) {
  if (!page || JS::GetClass(page) != &kPageClass) return;
  JS::SetReservedSlot(page, JSCLASS_GLOBAL_SLOT_COUNT + unsigned(PageReference::Context),
                      context ? JS::PrivateValue(context) : JS::UndefinedValue());
}
BrowsingContext* GetPageContext(JSObject* page) {
  if (!page || JS::GetClass(page) != &kPageClass) return nullptr;
  const JS::Value value = JS::GetReservedSlot(page, JSCLASS_GLOBAL_SLOT_COUNT + unsigned(PageReference::Context));
  return value.isUndefined() ? nullptr : static_cast<BrowsingContext*>(value.toPrivate());
}
bool InvalidatePageFrames(JSContext* cx, JS::HandleObject page) {
  if (!page || JS::GetClass(page) != &kPageClass) return true;
  PageFrames* frames = FramesOf(page);
  if (!frames || !frames->resolved) return true;
  JSAutoRealm realm(cx, page);
  for (size_t i = 0; i < frames->resolved; ++i) {
    JS::ObjectOpResult removed;
    if (!JS_DeleteElement(cx, page, uint32_t(i), removed)) return false;
  }
  frames->resolved = 0;
  return true;
}

bool ReadPageReference(JS::HandleObject page, PageReference slot, JS::MutableHandleValue value) {
  if (!page || JS::GetClass(page) != &kPageClass || slot >= PageReference::Count) return false;
  value.set(JS::GetReservedSlot(page, JSCLASS_GLOBAL_SLOT_COUNT + unsigned(slot)));
  return true;
}
bool WritePageReference(JS::HandleObject page, PageReference slot, JS::HandleValue value) {
  if (!page || JS::GetClass(page) != &kPageClass || slot >= PageReference::Count) return false;
  JS::SetReservedSlot(page, JSCLASS_GLOBAL_SLOT_COUNT + unsigned(slot), value);
  return true;
}

JSObject* CreatePage(JSContext* cx, JS::HandleObject sameOrigin, bool withWindowProxy) {
  JS::RealmOptions options;
  if (sameOrigin) options.creationOptions().setExistingCompartment(sameOrigin);
  else options.creationOptions().setNewCompartmentAndZone();
  // As the donor's window globals (XPCJSContext SetPrefableRealmOptions with
  // javascript.options.shared_memory on; nsGlobalWindowOuter without
  // cross-origin isolation): Atomics exists, the SharedArrayBuffer global
  // constructor is not defined.
  options.creationOptions().setSharedMemoryAndAtomicsEnabled(true)
      .setDefineSharedArrayBufferConstructor(false);
  options.behaviors().setReduceTimerPrecisionCallerType({0});
  JS::RootedObject page(cx, JS_NewGlobalObject(cx, &kPageClass, nullptr,
      JS::DontFireOnNewGlobalHook, options));
  if (!page) return nullptr;
  // Install the SpiderMonkey Debugger while cx is still in the caller realm
  // (a different compartment from the new page). Each navigation creates a
  // new page global, so the hook must be attached per page.
#ifdef RUYIJS_HAVE_DEBUGGER_DUMP
  if (getenv("RUYIJS_DEBUGGER_DUMP")) {
    js::standalone_trace::InstallDebuggerForPage(cx, page);
  }
#endif
  {
    JSAutoRealm realm(cx, page);
    if (withWindowProxy) {
      JS::RootedObject proxy(cx, NewPageWindowProxy(cx, page));
      if (!proxy) return nullptr;
      // no-trace build: js::ruyijs_window_proxy::SetWindowProxy is gone with the
      // trace commit, so the global keeps its stock internal WindowProxy. The
      // proxy object above is still created and rooted for callers that expect
      // one, but it is not installed as the page's WindowProxy hook.
    }
    if (!JS::InitRealmStandardClasses(cx)) return nullptr;
    JS_FireOnNewGlobalObject(cx, page);
  }
  return page;
}

bool ToUTF8(JSContext* cx, JS::HandleString input, std::string* output) {
  JSLinearString* linear = JS_EnsureLinearString(cx, input);
  if (!linear) return false;
  const size_t size = JS::GetDeflatedUTF8StringLength(linear);
  JS::UniqueChars encoded = JS_EncodeStringToUTF8(cx, input);
  if (!encoded) return false;
  output->assign(encoded.get(), size);
  return true;
}

bool Evaluate(JSContext* cx, JS::HandleObject page, JS::HandleString code,
              const char* filename, Checkpoint checkpoint,
              JS::MutableHandleValue value, bool* success, const EvalOptions& evalOptions,
              const char* introduction, bool host, bool frame) {
  execution_scheduling::BeginPageOperation(cx, page);
  JS::AutoStableStringChars characters(cx);
  if (!characters.initTwoByte(cx, code)) return false;
  {
    JSAutoRealm realm(cx, page);
    JS::CompileOptions options(cx);
    // A script run synchronously for a page script (a DOM-inserted inline
    // script) names that caller, as the donor ScriptLoader does: the stack
    // then reads "<url> line <n> > injectedScript".
    JS::RootedScript introducer(cx);
    if (introduction) options.setIntroductionInfoToCaller(cx, introduction, &introducer);
    options.setFileAndLine(filename, 1);
    // Public ruyijs applies offsets only when BOTH values are nonnegative.
    if (evalOptions.line() >= 0 && evalOptions.col() >= 0) {
      options.setFileAndLine(filename, uint32_t(evalOptions.line()) + 1);
      options.setColumn(JS::ColumnNumberOneOrigin(uint32_t(evalOptions.col()) + 1));
    }
    JS::SourceText<char16_t> source;
    if (!source.init(cx, characters.twoByteChars(), characters.length(),
                     JS::SourceOwnership::Borrowed))
      return false;
    JS::RootedScript script(cx, JS::Compile(cx, options, source));
    if (script && host) browser_environment::MarkHostScript(script);
    *success = script && JS_ExecuteScript(cx, script, value);
    if (!*success) {
      // A frame document's uncaught error belongs to that frame's error stream:
      // record and clear it, so the parent's parse is unaffected and the host
      // never sees the child's exception as its own request failure.
      if (frame) {
        CaptureCallbackFailure(cx);
      } else {
        CaptureOperationFailure(cx);
      }
      value.setUndefined();
    }
    checkpoint(cx);
    if (JS_IsExceptionPending(cx)) {
      *success = false;
      if (frame) {
        CaptureCallbackFailure(cx);
      } else {
        CaptureOperationFailure(cx);
      }
    }
  }
  return JS_WrapValue(cx, value);
}
bool EvaluateHostExpression(JSContext* cx, const char* filename, const char16_t* chars, size_t length,
                            JS::MutableHandleValue value) {
  JS::CompileOptions options(cx);
  options.setFileAndLine(filename, 1);
  JS::SourceText<char16_t> source;
  if (!source.init(cx, chars, length, JS::SourceOwnership::Borrowed)) return false;
  JS::RootedScript script(cx, JS::Compile(cx, options, source));
  if (!script) return false;
  browser_environment::MarkHostScript(script);
  return JS_ExecuteScript(cx, script, value);
}
}
