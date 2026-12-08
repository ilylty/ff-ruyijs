#include "runtime/page_helpers.h"
#include "jsapi.h"
#include "js/CallAndConstruct.h"
#include "js/PropertyAndElement.h"
#include "js/Realm.h"
#include "js/Id.h"
#include "runtime/standalone_trace.h"

namespace ruyijs {
PageHelpers::PageHelpers(JSContext* cx, JS::HandleObject page)
    : cx_(cx), page_(cx, page), helpers_(cx) {}
bool PageHelpers::Ensure() {
  if (helpers_) return true;
  JS::RootedObject holder(cx_, JS_NewPlainObject(cx_));
  JS::RootedValue helpers(cx_);
  if (!holder || !DefineHostHelpers(cx_, holder) ||
      !JS_GetProperty(cx_, holder, "ruyijs", &helpers)) return false;
  helpers_ = &helpers.toObject();
  // no-trace build: the page-visible bridge name is never published.
  const std::string bridgeName;
  if (!bridgeName.empty()) {
    JS::RootedString key(cx_, JS_NewStringCopyN(cx_, bridgeName.c_str(),
                                                bridgeName.size()));
    JS::RootedId id(cx_);
    if (!key || !JS_StringToId(cx_, key, &id) ||
        !JS_DefinePropertyById(cx_, page_, id, helpers, JSPROP_ENUMERATE))
      return false;
  }
  return true;
}
bool PageHelpers::Call(const char* method, const JS::HandleValueArray& args,
                         JS::MutableHandleValue result) {
  JSAutoRealm realm(cx_, page_);
  return Ensure() && JS_CallFunctionName(cx_, helpers_, method, args, result);
}
bool PageHelpers::Enabled() const {
  return trace::Enabled();
}
}
