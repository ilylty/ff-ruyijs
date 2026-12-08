#ifndef RUYIJS_WEB_TRUSTED_TYPES_REALM_H
#define RUYIJS_WEB_TRUSTED_TYPES_REALM_H
#include <memory>
#include <string>
#include "js/RootingAPI.h"
#include "js/TypeDecls.h"

namespace ruyijs { class PageHelpers; }
namespace ruyijs::web_security { class Realm; }
namespace ruyijs::web_trusted_types {
struct State;
enum class ValueKind : int32_t { HTML = 0, Script = 1, ScriptURL = 2 };
// The Trusted Types owner of one Window or Worker realm (docs/owners/TRUSTED_TYPES.md).
// It lives as long as the browsing context or worker service that installed it.
class Realm final {
 public:
  Realm(JSContext* cx, JS::HandleObject page, PageHelpers& helpers);
  ~Realm();
  Realm(const Realm&) = delete;
  Realm& operator=(const Realm&) = delete;
  // Installs the five interfaces and `trustedTypes`: on the window itself, or on
  // `globalPrototype` (WorkerGlobalScope.prototype) for a worker. Also installs
  // the process-wide eval hook once.
  bool Install(JS::HandleObject globalPrototype = nullptr);
  // Binds this factory to the browsing context's Content Security owner.
  void SetSecurity(web_security::Realm* security);
  // A new document clears CSP-created names. The factory object and its
  // defaultPolicy slot survive the context load, matching PRO.
  void ResetCreatedNames();
 private:
  std::unique_ptr<State> state_;
};
// HostGetCodeForEval: a TrustedScript from any realm yields its string; every
// other object yields no code, so eval returns it unchanged.
bool CodeForEval(JSContext* cx, JS::HandleObject code, JS::MutableHandle<JSString*> out);
bool IsTrustedScriptObject(JSObject* object);
// Extracts the string slot if `object` (unwrapped cross-realm) is a TrustedType
// of `kind`. Sets *matched = false when it is not that type.
bool GetTrustedValueString(JSContext* cx, JSObject* object, ValueKind kind,
                           JS::MutableHandleString out, bool* matched);
// Fast check: whether `target_global` (or current realm when null) has any
// enforcing or report-only `require-trusted-types-for 'script'` CSP directive.
bool RequiresTrustedTypes(JSContext* cx, JS::HandleObject target_global);
// W3C Trusted Types GetTrustedTypesCompliantString (donor TrustedTypeUtils.cpp).
bool GetCompliantString(JSContext* cx, JS::HandleValue input, ValueKind kind,
                        const char* sink, JS::HandleObject target_global,
                        bool null_is_empty, JS::MutableHandleString out);
bool IsEventHandlerAttribute(const std::u16string& lower_attr);
}
#endif
