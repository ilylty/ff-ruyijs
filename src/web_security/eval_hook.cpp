// The engine's dynamic-code hook for the Content Security owner (docs/owners/
// CONTENT_SECURITY.md). One JSContext per thread (a shared engine runs each
// session on its own): the thread's current JSSecurityCallbacks are copied once
// (keeping Trusted Types' codeForEvalGets and the shell's subsumes) and
// contentSecurityPolicyAllows is set; it finds
// the owner of the evaluating realm and asks its policies. A realm without an
// owner or without policies falls through to the previous checker.
#include "web_security/realm.h"
#include "web_security/state.h"
#include "web_trusted_types/realm.h"
#include "js/Exception.h"
#include "js/Principals.h"
#include "js/Realm.h"
#include "js/String.h"
#include <utility>
#include <vector>

namespace ruyijs::web_security {
namespace {
std::vector<std::pair<JS::Realm*, Realm*>>& Registry() {
  thread_local std::vector<std::pair<JS::Realm*, Realm*>> registry;
  return registry;
}
thread_local JSCSPEvalChecker previous = nullptr;
bool IsTrustedScriptArg(JSContext* cx, JS::HandleValue value, JS::HandleString expected,
                        bool* trusted) {
  *trusted = false;
  if (!value.isObject()) return true;
  JS::RootedString data(cx);
  bool matched = false;
  if (!web_trusted_types::GetTrustedValueString(
          cx, &value.toObject(), web_trusted_types::ValueKind::Script, &data, &matched))
    return false;
  if (!matched) return true;
  int32_t cmp = 0;
  if (!JS_CompareStrings(cx, data, expected, &cmp)) return false;
  *trusted = cmp == 0;
  return true;
}
bool Allows(JSContext* cx, JS::RuntimeCode kind, JS::HandleString code, JS::CompilationType type,
            JS::Handle<JS::StackGCVector<JSString*>> parameters, JS::HandleString body,
            JS::Handle<JS::StackGCVector<JS::Value>> parameterArgs, JS::HandleValue bodyArg,
            bool* canCompile) {
  *canCompile = true;
  if (previous && !previous(cx, kind, code, type, parameters, body, parameterArgs, bodyArg, canCompile))
    return false;
  if (!*canCompile) return true;
  // 'wasm-unsafe-eval' is not enforced (D133): WebAssembly compiles as before.
  if (kind != JS::RuntimeCode::JS) return true;
  JS::Realm* current = JS::GetCurrentRealmOrNull(cx);
  Realm* owner = nullptr;
  for (const auto& [realm, candidate] : Registry()) {
    if (realm == current) { owner = candidate; break; }
  }
  if (!owner) return true;

  // Step 2 of HTML HostEnsureCanCompileStrings (donor TrustedTypeUtils.cpp:848-980).
  // CompilationType::Undefined is used by string timers, which run Trusted Types
  // directly before asking CSP 'unsafe-eval'.
  if (type != JS::CompilationType::Undefined &&
      owner->RequireTrustedTypesForScript() != Realm::TrustedTypesState::None) {
    bool isTrusted = true;
    if (type == JS::CompilationType::DirectEval || type == JS::CompilationType::IndirectEval) {
      if (body) {
        if (!IsTrustedScriptArg(cx, bodyArg, body, &isTrusted)) return false;
      } else {
        isTrusted = bodyArg.isObject() && web_trusted_types::IsTrustedScriptObject(&bodyArg.toObject());
      }
    } else {
      if (body) {
        if (!IsTrustedScriptArg(cx, bodyArg, body, &isTrusted)) return false;
      }
      if (isTrusted) {
        const size_t count = parameterArgs.length() < parameters.length()
                                 ? parameterArgs.length()
                                 : parameters.length();
        for (size_t i = 0; i < count; ++i) {
          JS::RootedValue argVal(cx, parameterArgs[i]);
          JS::RootedString paramStr(cx, parameters[i]);
          if (!IsTrustedScriptArg(cx, argVal, paramStr, &isTrusted)) return false;
          if (!isTrusted) break;
        }
      }
    }
    if (!isTrusted) {
      const char* sink = type == JS::CompilationType::Function ? "Function" : "eval";
      JS::RootedValue codeVal(cx, JS::StringValue(code));
      JS::RootedString compliant(cx);
      JS::RootedObject noTarget(cx);
      if (!web_trusted_types::GetCompliantString(
              cx, codeVal, web_trusted_types::ValueKind::Script, sink, noTarget, false,
              &compliant)) {
        // Donor TrustedTypeUtils.cpp:975-978: suppress callback/type error so
        // SpiderMonkey throws EvalError.
        JS_ClearPendingException(cx);
        *canCompile = false;
        return true;
      }
      int32_t cmp = 0;
      if (!JS_CompareStrings(cx, compliant, code, &cmp)) return false;
      if (cmp != 0) {
        *canCompile = false;
        return true;
      }
    }
  }

  return owner->AllowEval(code, canCompile);
}
bool Install(JSContext* cx) {
  thread_local JSSecurityCallbacks callbacks;
  thread_local bool installed = false;
  if (installed) return true;
  if (const JSSecurityCallbacks* current = JS_GetSecurityCallbacks(cx)) callbacks = *current;
  previous = callbacks.contentSecurityPolicyAllows;
  callbacks.contentSecurityPolicyAllows = Allows;
  JS_SetSecurityCallbacks(cx, &callbacks);
  installed = true;
  return true;
}
}  // namespace

bool RegisterEvalHook(JSContext* cx, JS::HandleObject page, Realm* realm) {
  if (!Install(cx)) return false;
  JS::Realm* target = JS::GetObjectRealmOrNull(page);
  if (!target) return false;
  for (auto& entry : Registry())
    if (entry.first == target) { entry.second = realm; return true; }
  Registry().emplace_back(target, realm);
  return true;
}
void UnregisterEvalHook(Realm* realm) {
  auto& registry = Registry();
  for (size_t i = 0; i < registry.size();)
    if (registry[i].second == realm) registry.erase(registry.begin() + i); else ++i;
}
}  // namespace ruyijs::web_security
