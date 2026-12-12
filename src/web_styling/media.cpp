// matchMedia and MediaQueryList (T17). The matches value is evaluated on every
// access from the original browsing context's viewport and screen sources.
// MediaQueryList inherits from EventTarget per CSSOM View / Firefox 160.
#include "runtime/cf_access_log.h"
#include "runtime/page_helpers.h"
#include "web_styling/condition_environment.h"
#include "js/CallAndConstruct.h"
#include "js/Realm.h"
#include "js/ValueArray.h"
#include "web_styling/internal.h"

namespace ruyijs::web_styling {
namespace {
enum MediaSlot { kMediaQuery = 0, kMediaState = 1, kMediaOnChange = 2 };

State* MediaStateOf(JS::HandleObject self) {
  return static_cast<State*>(JS::GetReservedSlot(self, kMediaState).toPrivate());
}
bool MediaReceiver(JSContext* cx, const JS::CallArgs& args, JS::MutableHandleObject self) {
  return detail::CheckReceiver(cx, args.thisv(), &kMediaQueryClass, self,
                               "MediaQueryList member called on an incompatible receiver");
}
bool QueryOf(JSContext* cx, JS::HandleObject self, std::string* out) {
  JS::Value slot = JS::GetReservedSlot(self, kMediaQuery);
  if (!slot.isString()) { out->clear(); return true; }
  JS::RootedString text(cx, slot.toString());
  return detail::StringToAscii(cx, text, out);
}
bool Evaluate(State& state, const std::string& query, bool* out) {
  ruyijs::domain::styling::CssMediaEnvironment environment;
  if(!ReadConditionEnvironment(state,&environment)) return false;
  *out=ruyijs::domain::styling::CssMediaCondition(query,environment);
  return true;
}
bool CallEventTargetMethod(JSContext* cx, JS::HandleObject self, const char* method,
                           JS::HandleValue listener) {
  if (!listener.isObject()) return true;
  JS::RootedValue fn(cx);
  if (!JS_GetProperty(cx, self, method, &fn) || !fn.isObject()) return true;
  JS::RootedString type(cx, JS_NewStringCopyZ(cx, "change"));
  if (!type) return false;
  JS::RootedValueArray<2> argv(cx);
  argv[0].setString(type);
  argv[1].set(listener);
  JS::RootedValue receiver(cx, JS::ObjectValue(*self)), ignored(cx);
  return JS::Call(cx, receiver, fn, argv, &ignored);
}
bool MediaGet(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject self(cx);
  if (!MediaReceiver(cx, args, &self)) return false;
  std::string query;
  if (!QueryOf(cx, self, &query)) return false;
  JS::RootedString out(cx, JS_NewStringCopyUTF8N(cx, JS::UTF8Chars(query.data(), query.size())));
  if (!out) return false;
  args.rval().setString(out);
  return true;
}
bool MatchesGet(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject self(cx);
  if (!MediaReceiver(cx, args, &self)) return false;
  cf_log::observe_full("MediaQueryList", "matches", 0);
  State& state = *MediaStateOf(self);
  std::string query;
  bool matches = false;
  if (!QueryOf(cx, self, &query) || !Evaluate(state, query, &matches)) return false;
  args.rval().setBoolean(matches);
  return true;
}
bool OnChangeGet(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject self(cx);
  if (!MediaReceiver(cx, args, &self)) return false;
  args.rval().set(JS::GetReservedSlot(self, kMediaOnChange));
  return JS_WrapValue(cx, args.rval());
}
bool OnChangeSet(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject self(cx);
  if (!MediaReceiver(cx, args, &self)) return false;
  State& state = *MediaStateOf(self);
  JS::RootedValue previous(cx, JS::GetReservedSlot(self, kMediaOnChange));
  JS::RootedValue desired(cx, args.get(0));
  if (!desired.isObject() || !JS::IsCallable(&desired.toObject())) desired.setNull();
  {
    JSAutoRealm realm(cx, state.page);
    if (!JS_WrapValue(cx, &desired) || !JS_WrapValue(cx, &previous)) return false;
    if (previous.isObject() && !CallEventTargetMethod(cx, self, "removeEventListener", previous))
      return false;
    JS::SetReservedSlot(self, kMediaOnChange, desired);
    if (desired.isObject() && !CallEventTargetMethod(cx, self, "addEventListener", desired))
      return false;
  }
  args.rval().setUndefined();
  return true;
}
bool LegacyListener(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject self(cx);
  if (!MediaReceiver(cx, args, &self)) return false;
  const bool add = WebKit::Slot(args) == 0;
  JS::RootedValue cb(cx, args.get(0));
  if (cb.isObject() && JS::IsCallable(&cb.toObject())) {
    State& state = *MediaStateOf(self);
    JSAutoRealm realm(cx, state.page);
    if (!JS_WrapValue(cx, &cb)) return false;
    if (!CallEventTargetMethod(cx, self, add ? "addEventListener" : "removeEventListener", cb))
      return false;
  }
  args.rval().setUndefined();
  return true;
}
bool MatchMedia(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  if(!argc) return WebKit::Fail(cx,"matchMedia requires a query");
  State& state = *detail::Self(args);
  const bool is_page =
      args.thisv().isUndefined() ||
      (args.thisv().isObject() &&
       ruyijs::UnwrapPageProxy(&args.thisv().toObject()) == state.page.get());
  if (!is_page) return WebKit::Fail(cx, "matchMedia called on an incompatible receiver");
  std::string query;
  if (!detail::ToAscii(cx, args.get(0), &query)) return false;
  ruyijs::domain::styling::MediaListValue media;media.set(query);query=media.text();
  // Logged after the one ToString the page already observes, so the access
  // log never adds a conversion the real browser would not make.
  cf_log::access("matchMedia", query);
  cf_log::observe_full("Window", "matchMedia", 2);
  JS::RootedString text(cx, JS_NewStringCopyUTF8N(cx, JS::UTF8Chars(query.data(), query.size())));
  JS::RootedObject object(cx, JS_NewObjectWithGivenProto(cx, &kMediaQueryClass,
                                                        state.mediaQuery.prototype));
  if (!text || !object) return false;
  JS::SetReservedSlot(object, kMediaQuery, JS::StringValue(text));
  JS::SetReservedSlot(object, kMediaState, JS::PrivateValue(&state));
  JS::SetReservedSlot(object, kMediaOnChange, JS::NullValue());
  if (state.attachEventTarget && !state.attachEventTarget(state.eventTargetContext, object))
    return false;
  args.rval().setObject(*object);
  return true;
}
}  // namespace

const JSClass kMediaQueryClass = {"MediaQueryList", JSCLASS_HAS_RESERVED_SLOTS(3)};

bool InstallMedia(State& state) {
  WebKit& kit = state.kit;
  JS::RootedObject parentProto(kit.cx, JS::GetRealmObjectPrototype(kit.cx));
  JS::RootedObject eventTargetCtor(kit.cx);
  JS::RootedValue etVal(kit.cx), etProtoVal(kit.cx);
  if (JS_GetProperty(kit.cx, state.page, "EventTarget", &etVal) && etVal.isObject()) {
    eventTargetCtor = &etVal.toObject();
    if (JS_GetProperty(kit.cx, eventTargetCtor, "prototype", &etProtoVal) && etProtoVal.isObject())
      parentProto = &etProtoVal.toObject();
  }
  if (!kit.Define("MediaQueryList", &kMediaQueryClass, parentProto, WebKit::Reject, &state.mediaQuery))
    return false;
  if (eventTargetCtor && !JS_SetPrototype(kit.cx, state.mediaQuery.constructor, eventTargetCtor))
    return false;
  WebFace& face = state.mediaQuery;
  return detail::AccessorOn(kit, face.prototype, "MediaQueryList", "media", MediaGet,
                            nullptr, 0) &&
         detail::AccessorOn(kit, face.prototype, "MediaQueryList", "matches", MatchesGet,
                            nullptr, 0) &&
         detail::AccessorOn(kit, face.prototype, "MediaQueryList", "onchange", OnChangeGet,
                            OnChangeSet, 0) &&
         detail::MethodOn(kit, face.prototype, "MediaQueryList", "addListener", LegacyListener, 1,
                          0) &&
         detail::MethodOn(kit, face.prototype, "MediaQueryList", "removeListener", LegacyListener, 1,
                          1) &&
         detail::MethodOn(kit, state.page, "Window", "matchMedia", MatchMedia, 1, 0);
}
}  // namespace ruyijs::web_styling
