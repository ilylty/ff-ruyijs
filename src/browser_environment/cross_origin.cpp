// Cross-origin WindowProxy / Location views (cross_origin.h): the window
// registry, the per-access same-origin check and the one view per window.
#include "browser_environment/cross_origin_internal.h"
#include "browser_environment/state.h"
#include "runtime/page_helpers.h"
#include "jsapi.h"
#include "jsfriendapi.h"
#include "js/CallAndConstruct.h"
#include "js/PropertyAndElement.h"
#include "js/Realm.h"
#include "js/ScriptPrivate.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace ruyijs::browser_environment {
namespace {
// The windows of one Context, which runs on one thread (a shared engine runs
// each session on its own).
std::vector<State*>& Windows() { thread_local std::vector<State*> list; return list; }
bool Forward(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject callee(cx, &args.callee());
  JS::RootedValue target(cx, js::GetFunctionNativeReserved(callee, 0));
  JS::RootedString name(cx, js::GetFunctionNativeReserved(callee, 1).toString());
  JS::RootedObject object(cx, &target.toObject());
  JS::UniqueChars text = JS_EncodeStringToUTF8(cx, name);
  if (!text) return false;
  JS::RootedValue result(cx);
  {
    JSAutoRealm realm(cx, object);
    JS::RootedValue receiver(cx, JS::ObjectValue(*object));
    JS::RootedValue method(cx);
    if (!JS_GetProperty(cx, object, text.get(), &method)) return false;
    JS::RootedValueVector values(cx);
    for (unsigned i = 0; i < args.length(); ++i) {
      JS::RootedValue arg(cx, args[i]);
      if (!JS_WrapValue(cx, &arg) || !values.append(arg)) return false;
    }
    if (!JS::Call(cx, receiver, method, JS::HandleValueArray(values), &result)) return false;
  }
  if (!JS_WrapValue(cx, &result)) return false;
  args.rval().set(result);
  return true;
}
JSObject* NewView(JSContext* cx, const js::BaseProxyHandler* handler, JS::HandleObject real, JSObject* owner) {
  JS::RootedValue priv(cx, JS::ObjectValue(*real));
  JS::RootedObject cache(cx, JS_NewObjectWithGivenProto(cx, nullptr, nullptr));
  JS::RootedObject proxy(cx, cache ? js::NewProxyObject(cx, handler, priv, nullptr) : nullptr);
  if (!proxy) return nullptr;
  js::SetProxyReservedSlot(proxy, 0, JS::ObjectValue(*cache));
  js::SetProxyReservedSlot(proxy, 1, JS::ObjectValue(*owner));
  return proxy;
}
}  // namespace

JSObject* NewForwarder(JSContext* cx, JS::HandleObject target, const char* name) {
  JSFunction* fn = js::NewFunctionWithReserved(cx, Forward, std::strcmp(name, "postMessage") ? 0 : 1, 0, name);
  JS::RootedString text(cx, JS_NewStringCopyZ(cx, name));
  if (!fn || !text) return nullptr;
  JS::RootedObject object(cx, JS_GetFunctionObject(fn));
  js::SetFunctionNativeReserved(object, 0, JS::ObjectValue(*target));
  js::SetFunctionNativeReserved(object, 1, JS::StringValue(text));
  return object;
}
bool LocationView(JSContext* cx, State* owner, JS::HandleObject real, JS::MutableHandleValue out) {
  JSObject* caller = JS::CurrentGlobalOrNull(cx);
  for (const auto& entry : owner->crossLocations) {
    if (entry.first == caller) {
      out.setObject(*entry.second->get());
      return JS_WrapValue(cx, out);
    }
  }
  JS::RootedObject window(cx, owner->page);
  JSObject* view = NewView(cx, CrossOriginLocationHandler(), real, window);
  if (!view) return false;
  owner->crossLocations.emplace_back(caller, std::make_unique<JS::PersistentRootedObject>(cx, view));
  out.setObject(*owner->crossLocations.back().second->get());
  return JS_WrapValue(cx, out);
}
// Script privates are otherwise used only by module records (a URL string).
constexpr int32_t kHostScript = 0x52594a53;
void MarkHostScript(JSScript* script) { JS::SetScriptPrivate(script, JS::Int32Value(kHostScript)); }
bool HostCaller(JSContext* cx) {
  JS::Value value = JS::GetScriptedCallerPrivate(cx);
  return value.isInt32() && value.toInt32() == kHostScript;
}
void RegisterWindow(State* state) { Windows().push_back(state); }
void UnregisterWindow(State* state) {
  auto& list = Windows();
  list.erase(std::remove(list.begin(), list.end(), state), list.end());
}
State* WindowState(JSObject* global) {
  // A page global is exposed to script as its WindowProxy; the registry
  // stores the bare Window. Without this unwrap SameOriginWindows would see
  // no owner and silently report same-origin, so cross-origin WindowProxy
  // views would never be created (MessageEvent.source then collapses to the
  // caller's own WindowProxy instead of the sender's view).
  JSObject* window = UnwrapPageProxy(global);
  for (State* state : Windows())
    if (window && !state->worker && state->page.get() == window) return state;
  return nullptr;
}
namespace {
bool InheritsOriginState(const State& state) {
  if (state.sandboxedOrigin || !state.shared) return false;
  return state.frameUrl.empty() || state.frameUrl == "about:blank" ||
         state.frameUrl.rfind("about:blank?", 0) == 0 ||
         state.frameUrl.rfind("about:blank#", 0) == 0 ||
         state.frameUrl == "about:srcdoc";
}
}  // namespace
bool SameOriginWindows(JSContext* cx, JSObject* viewer, JSObject* target, bool* same) {
  State* a = WindowState(viewer);
  State* b = WindowState(target);
  *same = true;
  if (!a || !b || a == b) return true;
  while (InheritsOriginState(*a)) {
    State* parent = WindowState(a->parentWindow);
    if (!parent || parent == a) break;
    a = parent;
  }
  while (InheritsOriginState(*b)) {
    State* parent = WindowState(b->parentWindow);
    if (!parent || parent == b) break;
    b = parent;
  }
  if (a == b) return true;
  OriginValue x, y;
  {
    JSAutoRealm realm(cx, a->page);
    if (!a->ReadOriginValue(&x)) return false;
  }
  {
    JSAutoRealm realm(cx, b->page);
    if (!b->ReadOriginValue(&y)) return false;
  }
  using ruyijs::domain::browser_environment::OriginKind;
  *same = x.kind == OriginKind::Tuple && y.kind == OriginKind::Tuple && x.tuple == y.tuple;
  return true;
}
bool WindowView(JSContext* cx, JSObject* viewer, JS::HandleObject target, JS::MutableHandleValue out) {
  bool same = true;
  JSObject* caller = viewer ? viewer : JS::CurrentGlobalOrNull(cx);
  if (!SameOriginWindows(cx, caller, target, &same)) return false;
  State* owner = WindowState(target);
  if (same || !owner) {
    out.setObject(*target);
    return JS_WrapValue(cx, out);
  }
  JSObject* key = JS::CurrentGlobalOrNull(cx);
  for (const auto& entry : owner->crossWindows) {
    if (entry.first == key) {
      out.setObject(*entry.second->get());
      return JS_WrapValue(cx, out);
    }
  }
  JSObject* view = NewView(cx, CrossOriginWindowHandler(), target, target);
  if (!view) return false;
  owner->crossWindows.emplace_back(key, std::make_unique<JS::PersistentRootedObject>(cx, view));
  out.setObject(*owner->crossWindows.back().second->get());
  return JS_WrapValue(cx, out);
}
}  // namespace ruyijs::browser_environment
