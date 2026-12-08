// The one production installer of the Trusted Types owner for a Window or
// Worker realm, and the process-wide HostGetCodeForEval registration.
#include "web_trusted_types/internal.h"
#include "web_security/realm.h"
#include "runtime/page_helpers.h"
#include "jsapi.h"
#include "js/CallAndConstruct.h"
#include "js/Conversions.h"
#include "js/Exception.h"
#include "js/Object.h"
#include "js/Principals.h"
#include "js/Realm.h"
#include "js/String.h"
#include "js/ValueArray.h"
#include "mozilla/Maybe.h"
#include <utility>
#include <vector>

namespace ruyijs::web_trusted_types {
namespace {
std::vector<std::pair<JS::Realm*, State*>>& Registry() {
  thread_local std::vector<std::pair<JS::Realm*, State*>> registry;
  return registry;
}
void RegisterState(JS::HandleObject page, State* state) {
  JS::Realm* target = JS::GetObjectRealmOrNull(page);
  if (!target) return;
  for (auto& entry : Registry()) {
    if (entry.first == target) { entry.second = state; return; }
  }
  Registry().emplace_back(target, state);
}
void UnregisterState(State* state) {
  auto& registry = Registry();
  for (size_t i = 0; i < registry.size();) {
    if (registry[i].second == state) registry.erase(registry.begin() + i);
    else ++i;
  }
}
State* FindState(JSContext* cx, JS::HandleObject target_global) {
  JS::Realm* target = target_global ? JS::GetObjectRealmOrNull(target_global)
                                    : JS::GetCurrentRealmOrNull(cx);
  if (!target) return nullptr;
  for (const auto& [realm, state] : Registry()) {
    if (realm == target) return state;
  }
  return nullptr;
}
// The shell installs its JSSecurityCallbacks before any runtime code runs. They
// are copied once with codeForEvalGets added, keeping its CSP check and
// subsumes hook; one thread has one JSContext (a shared engine runs each
// session on its own thread).
bool InstallEvalHook(JSContext* cx) {
  thread_local JSSecurityCallbacks callbacks;
  thread_local bool installed = false;
  if (installed) return true;
  if (const JSSecurityCallbacks* current = JS_GetSecurityCallbacks(cx)) callbacks = *current;
  callbacks.codeForEvalGets = CodeForEval;
  JS_SetSecurityCallbacks(cx, &callbacks);
  installed = true;
  return true;
}
}
Realm::Realm(JSContext* cx, JS::HandleObject page, PageHelpers& helpers)
    : state_(std::make_unique<State>(cx, page, helpers)) {}
Realm::~Realm() {
  if (state_) UnregisterState(state_.get());
}
bool Realm::Install(JS::HandleObject globalPrototype) {
  State& state = *state_;
  JSAutoRealm realm(state.cx, state.kit.page);
  JS::RootedObject target(state.cx, globalPrototype ? globalPrototype.get()
                                                    : state.kit.page.get());
  if (!InstallEvalHook(state.cx) || !InstallValues(state) || !InstallPolicy(state) ||
      !InstallFactory(state, target, globalPrototype ? "WorkerGlobalScope" : "Window"))
    return false;
  RegisterState(state.kit.page, &state);
  return true;
}
void Realm::SetSecurity(web_security::Realm* security) {
  state_->security = security;
}
void Realm::ResetCreatedNames() { state_->createdPolicyNames.clear(); }

bool RequiresTrustedTypes(JSContext* cx, JS::HandleObject target_global) {
  State* state = FindState(cx, target_global);
  return state && state->security &&
         state->security->RequireTrustedTypesForScript() !=
             web_security::Realm::TrustedTypesState::None;
}

bool GetCompliantString(JSContext* cx, JS::HandleValue input, ValueKind kind,
                        const char* sink, JS::HandleObject target_global,
                        bool null_is_empty, JS::MutableHandleString out) {
  if (input.isObject()) {
    bool matched = false;
    if (!GetTrustedValueString(cx, &input.toObject(), kind, out, &matched)) return false;
    if (matched) return true;
  }
  JS::RootedString inputStr(cx);
  if (null_is_empty && input.isNull()) {
    inputStr = JS_GetEmptyString(cx);
  } else {
    inputStr = JS::ToString(cx, input);
  }
  if (!inputStr) return false;
  if (kind == ValueKind::ScriptURL) {
    inputStr = WellFormed(cx, inputStr);
    if (!inputStr) return false;
  }

  State* state = FindState(cx, target_global);
  if (!state || !state->security || !state->factory) {
    out.set(inputStr);
    return true;
  }
  const auto ttState = state->security->RequireTrustedTypesForScript();
  if (ttState == web_security::Realm::TrustedTypesState::None) {
    out.set(inputStr);
    return true;
  }

  // Step 4: ProcessValueWithADefaultPolicy (donor TrustedTypeUtils.cpp:183-264).
  JS::RootedValue defVal(cx, JS::GetReservedSlot(state->factory, FactoryDefault));
  if (defVal.isObject()) {
    JS::RootedObject defPolicy(cx, &defVal.toObject());
    JS::RootedValue callback(cx, JS::GetReservedSlot(defPolicy, PolicyCallback + int(kind)));
    if (callback.isObject()) {
      static const char* const kTypeNames[3] = {"TrustedHTML", "TrustedScript", "TrustedScriptURL"};
      mozilla::Maybe<JSAutoRealm> ar;
      if (JS::GetCurrentRealmOrNull(cx) != JS::GetObjectRealmOrNull(state->kit.page)) {
        ar.emplace(cx, state->kit.page);
      }
      auto propagateError = [&]() -> bool {
        if (ar.isSome()) {
          JS::RootedValue exc(cx);
          const bool hasExc = JS_GetPendingException(cx, &exc);
          if (hasExc) JS_ClearPendingException(cx);
          ar.reset();
          if (hasExc) {
            if (!JS_WrapValue(cx, &exc)) return false;
            JS_SetPendingException(cx, exc);
          }
        }
        return false;
      };
      JS::RootedValue argInput(cx, JS::StringValue(inputStr));
      if (ar.isSome() && !JS_WrapValue(cx, &argInput)) return propagateError();
      JS::RootedString typeName(cx, JS_NewStringCopyZ(cx, kTypeNames[int(kind)]));
      JS::RootedString sinkStr(cx, JS_NewStringCopyZ(cx, sink ? sink : ""));
      if (!typeName || !sinkStr) return propagateError();
      JS::RootedValueArray<3> argv(cx);
      argv[0].set(argInput);
      argv[1].setString(typeName);
      argv[2].setString(sinkStr);
      JS::RootedValue result(cx), receiver(cx, JS::UndefinedValue());
      if (!JS::Call(cx, receiver, callback, argv, &result)) return propagateError();
      if (!result.isNullOrUndefined()) {
        JS::RootedString converted(cx, JS::ToString(cx, result));
        if (!converted) return propagateError();
        if (kind == ValueKind::ScriptURL) {
          converted = WellFormed(cx, converted);
          if (!converted) return propagateError();
        }
        if (ar.isSome()) {
          JS::RootedValue wrapped(cx, JS::StringValue(converted));
          ar.reset();
          if (!JS_WrapValue(cx, &wrapped)) return false;
          out.set(wrapped.toString());
        } else {
          out.set(converted);
        }
        return true;
      }
      ar.reset();
    }
  }

  // Step 5: Report sink type mismatch violation; enforce or pass through on report-only.
  bool blocked = false;
  if (!state->security->ReportTrustedTypesSinkViolation(sink, inputStr, &blocked)) return false;
  if (!blocked) {
    out.set(inputStr);
    return true;
  }
  return Fail(cx, "Sink type mismatch violation blocked by CSP");
}
}
