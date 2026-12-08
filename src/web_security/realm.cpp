// The Content Security owner of one browsing context (docs/owners/
// CONTENT_SECURITY.md): the main document's policy list, meta delivery and
// inheritance, and the script-execution checks the existing execution points
// ask. Decisions are the engine-independent policy.cpp/policy_check.cpp.
#include "web_security/realm.h"
#include "web_security/state.h"
#include "web_crypto/digest_backend.h"
#include "browser_environment/environment.h"
#include "document_model/realm.h"
#include "js/CharacterEncoding.h"
#include "js/Realm.h"
#include "js/String.h"
#include <string_view>

namespace ruyijs::web_security {
namespace {
std::string Utf8(JSContext* cx, JS::HandleString text) {
  JS::UniqueChars bytes = JS_EncodeStringToUTF8(cx, text);
  return bytes ? std::string(bytes.get()) : std::string();
}
std::string Base64(const uint8_t* data, size_t size) {
  static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < size; i += 3) {
    const uint32_t n = (uint32_t(data[i]) << 16) | (i + 1 < size ? uint32_t(data[i + 1]) << 8 : 0) |
                       (i + 2 < size ? uint32_t(data[i + 2]) : 0);
    out += kTable[(n >> 18) & 63];
    out += kTable[(n >> 12) & 63];
    out += i + 1 < size ? kTable[(n >> 6) & 63] : '=';
    out += i + 2 < size ? kTable[n & 63] : '=';
  }
  return out;
}
// The inline source's base64 sha256/384/512, as the donor's nsCSPHashSrc
// hashes the UTF-8 text.
void Digests(const std::string& text, std::string digests[3]) {
  const web_crypto::HashAlgorithm kinds[3] = {web_crypto::HashAlgorithm::Sha256,
      web_crypto::HashAlgorithm::Sha384, web_crypto::HashAlgorithm::Sha512};
  for (int i = 0; i < 3; ++i) {
    web_crypto::DigestBytes digest;
    if (web_crypto::ComputeDigest(kinds[i], text.data(), text.size(), &digest))
      digests[i] = Base64(digest.data, digest.size);
  }
}
void MetaPolicy(void* context, const std::u16string& text) {
  static_cast<Realm*>(context)->AddPolicy(text);
}
bool HandlerPort(void* context, JS::HandleObject element, JS::HandleString source, bool* allowed) {
  auto* realm = static_cast<Realm*>(context);
  return realm->AllowHandler(element, source, allowed);
}
bool CheckAndReport(State& state, const ScriptRequest& request, JS::HandleObject element,
                    JS::HandleString source, bool* allowed) {
  const auto violations = Check(state.policies, request, state.DocumentUrl());
  bool blocked_any = false;
  const std::string blocked = request.eval ? "eval" : request.inline_code ? "inline" : request.url;
  for (const auto& violation : violations) {
    if (!violation.report_only) blocked_any = true;
    if (!ReportViolation(state, element, violation, blocked, source)) return false;
  }
  *allowed = !blocked_any;
  return true;
}
}  // namespace

std::string State::DocumentUrl() {
  JS::RootedValue href(cx);
  if (!environment.URL(&href) || !href.isString()) { JS_ClearPendingException(cx); return ""; }
  JS::RootedString text(cx, href.toString());
  return Utf8(cx, text);
}

Realm::Realm(JSContext* cx, JS::HandleObject page, interaction::Realm& events,
             browser_environment::Environment& environment, document_model::Realm& document)
    : state_(std::make_unique<State>(cx, page, events, environment, document)) {}
Realm::~Realm() {
  UnregisterEvalHook(this);
  Unbind();
}
bool Realm::Install() {
  if (!RegisterEvalHook(state_->cx, state_->page, this)) return false;
  state_->document.SetSecurityPorts(MetaPolicy, HandlerPort, this);
  state_->bound = true;
  return true;
}
void Realm::Unbind() {
  state_->holding = false;
  state_->held.clear();
  state_->task = nullptr;
  state_->taskContext = nullptr;
  if (!state_->bound) return;
  state_->document.SetSecurityPorts(nullptr, nullptr, nullptr);
  state_->bound = false;
}
void Realm::SetTaskPort(TaskPort port, void* context) {
  state_->task = port;
  state_->taskContext = context;
}
void Realm::AddPolicy(const std::u16string& text) {
  State& state = *state_;
  JS::RootedString value(state.cx, JS_NewUCStringCopyN(state.cx, text.data(), text.size()));
  if (!value) { JS_ClearPendingException(state.cx); return; }
  AddPolicy(Utf8(state.cx, value), false, true);
}
void Realm::AddPolicy(const std::string& text, bool report_only, bool via_meta) {
  // Leading/trailing HTML whitespace only; an empty value adds nothing
  // (donor CSP_ApplyMetaCSPToDoc). Meta CSP is never report-only.
  ParsePolicies(text, state_->DocumentUrl(), &state_->policies, report_only && !via_meta, via_meta);
}
void Realm::InheritFrom(const Realm& creator) { state_->policies = creator.state_->policies; }
void Realm::Reset() { state_->policies.clear(); ++state_->generation; }
bool Realm::Enforcing() const {
  for (const auto& policy : state_->policies)
    if (!policy.report_only) return true;
  return false;
}
bool Realm::AllowsPolicyName(const std::string& name, bool created) const {
  return web_security::AllowsPolicyName(state_->policies, name, created);
}
Realm::TrustedTypesState Realm::RequireTrustedTypesForScript() const {
  const auto violations = CheckTrustedTypesScript(state_->policies);
  if (violations.empty()) return TrustedTypesState::None;
  for (const auto& v : violations)
    if (!v.report_only) return TrustedTypesState::Enforce;
  return TrustedTypesState::ReportOnly;
}
bool Realm::ReportTrustedTypesSinkViolation(const char* sink, JS::HandleString source,
                                            bool* blocked) {
  *blocked = false;
  State& state = *state_;
  const auto violations = CheckTrustedTypesScript(state.policies);
  if (violations.empty()) return true;
  JSContext* cx = state.cx;
  // Format sample as "<sink>|<truncated source>", stripping the Function
  // anonymous prefix (donor TrustedTypeUtils.cpp::ReportSinkTypeMismatchViolations).
  std::u16string sample;
  if (sink) {
    for (const char* p = sink; *p; ++p) sample.push_back(char16_t(static_cast<unsigned char>(*p)));
  }
  sample.push_back(u'|');
  if (source) {
    const size_t length = JS_GetStringLength(source);
    size_t start = 0;
    if (sink && std::string_view(sink) == "Function") {
      static const char16_t* const kPrefixes[] = {
          u"function anonymous", u"async function anonymous",
          u"function* anonymous", u"async function* anonymous"};
      for (const char16_t* prefix : kPrefixes) {
        size_t plen = std::char_traits<char16_t>::length(prefix);
        if (length >= plen) {
          bool match = true;
          for (size_t i = 0; i < plen; ++i) {
            char16_t ch = 0;
            if (!JS_GetStringCharAt(cx, source, i, &ch)) return false;
            if (ch != prefix[i]) { match = false; break; }
          }
          if (match) { start = plen; break; }
        }
      }
    }
    const size_t remaining = length > start ? length - start : 0;
    size_t count = remaining < 40 ? remaining : 40;
    if (remaining > count) {
      char16_t next = 0;
      if (!JS_GetStringCharAt(cx, source, start + count, &next)) return false;
      if (next >= 0xdc00 && next <= 0xdfff) ++count;
    }
    for (size_t i = 0; i < count; ++i) {
      char16_t ch = 0;
      if (!JS_GetStringCharAt(cx, source, start + i, &ch)) return false;
      sample.push_back(ch);
    }
  }
  JS::RootedString sampleStr(cx, JS_NewUCStringCopyN(cx, sample.data(), sample.size()));
  if (!sampleStr) return false;
  JS::RootedObject none(cx);
  bool blocked_any = false;
  for (auto violation : violations) {
    violation.report_sample = true;
    if (!violation.report_only) blocked_any = true;
    if (!ReportViolation(state, none, violation, "trusted-types-sink", sampleStr)) return false;
  }
  *blocked = blocked_any;
  return true;
}
void Realm::BeginParse() { state_->holding = true; }
bool Realm::EndParse() { return FlushHeldReports(*state_); }

bool Realm::AllowScript(JS::HandleObject element, const std::string* url, JS::HandleString code,
                        bool parser_inserted, bool* allowed) {
  *allowed = true;
  State& state = *state_;
  if (state.policies.empty()) return true;
  JSContext* cx = state.cx;
  ScriptRequest request;
  request.directive = Directive::ScriptElem;
  request.parser_inserted = parser_inserted;
  JS::RootedValue nonce(cx);
  if (!state.document.Attribute(element, u"nonce", &nonce)) return false;
  if (nonce.isString()) {
    JS::RootedString text(cx, nonce.toString());
    request.nonce = Utf8(cx, text);
  }
  if (url) {
    request.url = *url;
  } else {
    request.inline_code = true;
    if (code && NeedsDigests(state.policies, Directive::ScriptElem)) Digests(Utf8(cx, code), request.digests);
  }
  return CheckAndReport(state, request, element, code, allowed);
}

bool Realm::AllowHandler(JS::HandleObject element, JS::HandleString source, bool* allowed) {
  *allowed = true;
  State& state = *state_;
  if (state.policies.empty()) return true;
  ScriptRequest request;
  request.directive = Directive::ScriptAttr;
  request.inline_code = true;
  if (NeedsDigests(state.policies, Directive::ScriptAttr)) Digests(Utf8(state.cx, source), request.digests);
  return CheckAndReport(state, request, element, source, allowed);
}

bool Realm::AllowEval(JS::HandleString source, bool* allowed) {
  *allowed = true;
  State& state = *state_;
  if (state.policies.empty()) return true;
  JS::RootedObject none(state.cx);
  ScriptRequest request;
  request.directive = Directive::Script;
  request.eval = true;
  return CheckAndReport(state, request, none, source, allowed);
}
}  // namespace ruyijs::web_security
