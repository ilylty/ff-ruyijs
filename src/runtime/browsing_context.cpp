#include "runtime/perf_trace.h"
#include "runtime/capabilities.h"
#include "runtime/lazy_domains.h"
#include "runtime/interface_objects.h"
#include "runtime/styling_tasks.h"
#include "runtime/styling_load_ports.h"
#include "runtime/worker_tasks.h"
#include "runtime/secure_exposure.h"
#include "runtime/user_activation_ports.h"
#include "runtime/browsing_context.h"
#include "execution_scheduling/realm.h"
#include "web_styling/computed_source.h"
#include "document_model/exception.h"
#include "runtime/adopted_ports.h"
#include "runtime/style_notification_ports.h"
#include "runtime/geometry_ports.h"
#include "runtime/object_url_ports.h"
#include "runtime/navigator_ports.h"
#include "runtime/binding_order.h"
#include "web_media/media_keys.h"
#include "web_media/realm.h"
#include "web_workers/state.h"
#include "js/Wrapper.h"
#include "runtime/runtime.h"
#include "runtime/module_session.h"
#include "resource_network/page_http.h"
#include "resource_network/abort.h"
#include "jsapi.h"

namespace ruyijs {
BrowsingContext::BrowsingContext(JSContext* context, JS::HandleObject global)
    : cx(context), page(context, global), loadCompletion(context) {}
namespace {
// Node identity comparison; the document_model state helper is internal.
bool SameNode(const document_model::NodeKey& a, const document_model::NodeKey& b) {
  return a.document == b.document && a.node == b.node;
}
// The runtime frame port: this browsing context's connected iframe count, read
// from the Document Model owner. browser_environment never sees the DOM.
size_t FrameCount(void* context) {
  auto* document = static_cast<document_model::Realm*>(context);
  return document ? document->IframeCount() : 0;
}
// The style-source ports: the Styling owner reads one element cascade
// input and the document ordered <style> sources from the Document
// Model owner, never a second tree index.
bool StyleChain(void* context, JS::HandleObject element,
                std::vector<document_model::StyleFrame>* chain, bool* is_element) {
  return static_cast<document_model::Realm*>(context)->ReadStyleChain(element, chain, is_element);
}
bool StyleSheets(void* context, std::vector<document_model::StyleSheetSource>* out) {
  return static_cast<document_model::Realm*>(context)->ReadStyleSheets(out);
}
bool StyleRelation(void* context,JS::HandleObject element,uint64_t document,uint64_t key,
                   document_model::StyleRelationFrame* out) {
  return static_cast<document_model::Realm*>(context)->ReadStyleRelation(element,document,key,out);
}
bool CanvasElementCheck(void* context, JS::HandleObject element, bool* result) {
  std::vector<document_model::StyleFrame> chain;
  return static_cast<document_model::Realm*>(context)->ReadStyleChain(element, &chain, result);
}
// The `src` of a frame element, read through the Document Model owner that
// holds the tree: the runtime keeps no attribute copy of its own. A missing
// attribute yields an empty reference, which leaves the child at about:blank.
bool FrameSource(BrowsingContext& parent, JS::HandleObject element, std::string* reference) {
  reference->clear();
  JS::RootedValue source(parent.cx);
  if (!parent.document->Attribute(element, u"src", &source)) return false;
  if (!source.isString()) return true;
  JS::RootedString text(parent.cx, source.toString());
  return ToUTF8(parent.cx, text, reference);
}
// The `srcdoc` of a frame element. Unlike `src` it is not a URL: a present
// attribute wins over `src` even when its value is the empty string (the same
// precedence Firefox applies), and the markup reaches the parser as-is.
bool FrameSrcdoc(BrowsingContext& parent, JS::HandleObject element, std::string* html,
                 bool* present) {
  *present = false;
  html->clear();
  JS::RootedValue source(parent.cx);
  if (!parent.document->Attribute(element, u"srcdoc", &source)) return false;
  if (!source.isString()) return true;
  *present = true;
  JS::RootedString text(parent.cx, source.toString());
  return ToUTF8(parent.cx, text, html);
}
bool FrameSandbox(BrowsingContext& parent, JS::HandleObject element,
                  bool* opaqueOrigin, bool* blockScripts) {
  *opaqueOrigin = false;
  *blockScripts = false;
  JS::RootedValue attr(parent.cx);
  if (!parent.document->Attribute(element, u"sandbox", &attr)) return false;
  if (!attr.isString()) return true;
  std::string raw;
  JS::RootedString text(parent.cx, attr.toString());
  if (!ToUTF8(parent.cx, text, &raw)) return false;
  bool allowSameOrigin = false, allowScripts = false;
  size_t i = 0;
  while (i < raw.size()) {
    while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t' || raw[i] == '\n' || raw[i] == '\r' || raw[i] == '\f')) ++i;
    size_t start = i;
    while (i < raw.size() && raw[i] != ' ' && raw[i] != '\t' && raw[i] != '\n' && raw[i] != '\r' && raw[i] != '\f') ++i;
    if (i > start) {
      std::string tok = raw.substr(start, i - start);
      for (char& c : tok) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
      if (tok == "allow-same-origin") allowSameOrigin = true;
      else if (tok == "allow-scripts") allowScripts = true;
    }
  }
  *opaqueOrigin = !allowSameOrigin;
  *blockScripts = !allowScripts;
  return true;
}
}
BrowsingContext::~BrowsingContext() {
  if (security) security->Unbind();
  if(resources)resources->Resources().SetHttpObservation(nullptr,nullptr,nullptr,nullptr);
  if (interaction) interaction->SetInputActivationPort(nullptr, nullptr);
  if (interaction) interaction->SetCloseWatcherPorts({}, nullptr);
  if (environment) environment->SetActivationClock(nullptr, nullptr);
  scheduling=nullptr;
  if(resources)resources->SetHttpEnvironment(nullptr,nullptr,nullptr,nullptr,nullptr);
  if (geometry) {
    geometry->SetExceptionPort(nullptr, nullptr);
    geometry->ClearProjections();
  }
  if (environment) {
    environment->SetSendBeaconPort(nullptr, nullptr);
    navigatorNetwork = nullptr;
    workerNetwork = nullptr;
    environment->SetPostTaskPort(nullptr, nullptr);
    environment->SetPostMessageTaskPort(nullptr, nullptr);
    environment->SetScrollEventPort(nullptr, nullptr);
    environment->SetMessagePort(nullptr, nullptr);
    environment->SetClonePort(nullptr, nullptr);
    environment->SetFrameCount(nullptr, nullptr);
    environment->SetFrameWindowPort(nullptr, nullptr);
    SetPageFrames(page, nullptr);
    SetPageContext(page, nullptr);
    environment->SetWindowNamePort(nullptr, nullptr);
    environment->SetViewportPort(nullptr, nullptr);
    environment->SetExceptionPort(nullptr, nullptr);
    environment->SetGraphicsPort(nullptr, nullptr);
    environment->SetGraphicsDescribe(nullptr, nullptr);
    environment->SetGpuPort(nullptr, nullptr);
    environment->SetGpuDescribe(nullptr, nullptr);
    environment->SetPermissionsPort(nullptr, nullptr);
    environment->SetPermissionsDescribe(nullptr, nullptr);
    environment->SetGeolocationPort(nullptr, nullptr);
    environment->SetSpeechPort(nullptr, nullptr);
    for (const char* group : {"canvas", "audio", "mediaFeatures", "rtc", "fonts"})
      environment->SetOwnerPort(group, nullptr, nullptr);
  }
  if (interaction) interaction->SetMicrotaskCheckpointPort(nullptr, nullptr);
  if (speech) speech->SetTaskPort(nullptr, nullptr);
  if (document) document->SetFileListPort(nullptr, nullptr);
  if (interaction) interaction->SetFileListPort(nullptr, nullptr);
  if (broadcastRoute) UnbindBroadcastRoute(*broadcastRoute);
  if (serviceWorker) {
    serviceWorker->SetTaskPort(nullptr, nullptr);
    serviceWorker->SetClient(nullptr, false, nullptr, nullptr);
  }
  if (rtc) {
    rtc->SetTaskPort(nullptr, nullptr);
    rtc->SetRemoteTrackPort(nullptr, nullptr);
  }
  if (media) media->SetCanvasSizePort(nullptr, nullptr);
  if (permissions) permissions->SetTaskPort(nullptr, nullptr);
  if (geolocation) {
    geolocation->SetTaskPort(nullptr, nullptr);
    geolocation->SetPermissionPort(nullptr, nullptr);
  }
  if (audio) audio->SetChannelPort(nullptr, nullptr);
  if (messaging) messaging->Retire();
  if (broadcast) {
    broadcast->SetTaskPort(nullptr, nullptr);
  }
  if (locks) locks->SetTaskPort(nullptr, nullptr);
  if (wakeLock) wakeLock->SetTaskPort(nullptr, nullptr);
  if (animation) {
    animation->SetSchedulingPorts({});
    animation->SetDocumentPorts({});
  }
  if (canvas) {
    if (document) document->SetCanvasDimensionPort(nullptr, nullptr);
    canvas->SetMatrixFactory(nullptr, nullptr);
    canvas->SetContextPort(nullptr, nullptr);
    canvas->SetCaptureStreamPort(nullptr, nullptr);
    canvas->SetElementCheck(nullptr, nullptr);
  }
  if (workers) {
    workers->Stop();
    workers->SetTaskPort(nullptr, nullptr);
    workers->SetLogicalClockPort(nullptr, nullptr);
    workers->SetObjectUrlPort(nullptr, nullptr);
    workers->SetEnvironmentPort(nullptr, nullptr);
    workers->SetScriptUrlPort(nullptr, nullptr);
    workers->SetServiceFactory(nullptr, nullptr);
  }
  if (observers) {
    observers->SetGeometryPorts(nullptr, nullptr, nullptr);
  }
  if (styling) {
    styling->SetEventTargetPort(nullptr, nullptr);
    styling->SetLoadPort(nullptr, nullptr);
    styling->SetLoadEventPort(nullptr, nullptr);
    styling->SetTaskPort(nullptr, nullptr);
    styling->SetDocumentPorts(nullptr, nullptr, nullptr);
    styling->SetDocumentNodePort(nullptr, nullptr);
    styling->SetDocumentSourcePorts(nullptr, nullptr, nullptr);
    styling->SetDocumentListPorts(nullptr, nullptr, nullptr);
    styling->SetAdoptedPorts(nullptr, nullptr, nullptr, nullptr);
    styling->SetExceptionPort(nullptr, nullptr);
  }
  if (document) {
    document->SetFormPorts(nullptr, nullptr, nullptr);
    document->SetImageLoadPort(nullptr, nullptr);
    document->SetOffsetGeometryPort(nullptr, nullptr);
    document->SetPointQueryPort(nullptr, nullptr);
    document->SetElementScrollPort({});
    document->SetMediaKeysCheckPort(nullptr, nullptr);
    document->SetTextTrackPorts({});
    document->SetTimeRangesPort({});
    document->SetStyleDeclarationPort({});
    document->SetGeometryFactory(nullptr);
    document->SetStyleNotifyPort(nullptr, nullptr);
    document->SetStyleElementPort(nullptr, nullptr);
    document->SetStyleDocumentListPort(nullptr, nullptr);
    document->SetAdoptedStylesListPort(nullptr, nullptr);
    document->SetFrameLifecycle(nullptr, nullptr, nullptr, nullptr);
  }
  if (!interaction) return;
  interaction->SetPathResolver(nullptr, nullptr, nullptr);
  interaction->SetExceptionReporter(nullptr, nullptr);
  interaction->SetReclaimPort(nullptr, nullptr);
  interaction->SetBrandPort(nullptr, nullptr);
  interaction->SetEventClockPort(nullptr, nullptr, nullptr);
}
bool BrowsingContext::Begin(BrowsingContext* parent, JS::HandleObject frameElement) {
  helpers = std::make_unique<PageHelpers>(cx, page);
  interaction = std::make_unique<interaction::Realm>(cx, page);
  environment = parent ? std::make_unique<browser_environment::Environment>(
                             cx, page, *parent->environment, frameElement)
                       : std::make_unique<browser_environment::Environment>(cx, page);
  return true;
}
bool BrowsingContext::BeginSuccessor(BrowsingContext& previous) {
  predecessor = &previous;
  helpers = std::make_unique<PageHelpers>(cx, page);
  interaction = std::make_unique<interaction::Realm>(cx, page);
  environment = std::make_unique<browser_environment::Environment>(
      cx, page, *previous.environment, browser_environment::Environment::Succession{});
  return true;
}
bool BrowsingContext::Finish(Frames& owner) {
  PerfScope totalScope("BrowsingContext::Finish");
  // An iframe shares Context-scoped state with its parent, a later top-level
  // document with the one it replaced; the first document creates it.
  BrowsingContext* origin = parent ? parent : predecessor;
  // The existing Environment prepares and resolves the native modern Touch
  // decision before derived installation, including startup without a profile.
  // Navigator's reported point count remains independent of interface exposure.
  {
    PerfScope s("  interaction");
    if (!interaction->Install(*helpers)) return false;
    interaction->SetAbortPorts({resource_network::IsAbortSignal, resource_network::AbortSignalled,
                                resource_network::AddAbortAlgorithm});
    bool touchEvents = false;
    if (!environment->TouchEventsEnabled(&touchEvents) ||
        !interaction->InstallDerived(touchEvents)) return false;
  }
  {
    PerfScope s("  console+env");
    console = std::make_unique<web_console::Realm>(
        cx, page, *helpers, origin ? &origin->console->log() : nullptr);
    if (!console->Install()) return false;
    if (origin) console->CopyClockFrom(*origin->console);
    if (!environment->Install(*interaction, *helpers)) return false;
  }
  {
    PerfScope s("  document");
    document = std::make_unique<document_model::Realm>(cx, page, *interaction, *environment, *helpers);
    if (!document->Install() || !interaction->Attach(page)) return false;
  }
  interaction->SetPathResolver([](void* context, JS::HandleObject target, JS::HandleString type,
                                  bool composed, JS::MutableHandleObjectVector path,
                                  std::vector<uint8_t>* flags) {
    return static_cast<document_model::Realm*>(context)->EventPath(target, type, composed, path, flags);
  }, [](void* context, JS::HandleObject original, JS::HandleObject against,
        JS::MutableHandleObject result, bool* inShadowTree) {
    return static_cast<document_model::Realm*>(context)->RetargetEventTarget(
        original, against, result, inShadowTree);
  }, document.get());
  interaction->SetExceptionReporter([](void* context, const char* name, const char* message) {
    return static_cast<document_model::Realm*>(context)->ThrowException(name, message);
  }, document.get());
  interaction->SetReclaimPort([](void* context) {
    static_cast<document_model::Realm*>(context)->Reclaim();
  }, document.get());
  // Event.timeStamp on the document's performance timeline: relative to its
  // time origin, clamped like performance.now() (Event::TimeStamp).
  interaction->SetEventClockPort([](void* context, double clock_ms) {
    auto& owner = *static_cast<BrowsingContext*>(context);
    JS::RootedObject page(owner.cx, owner.page);
    return owner.scheduling->OriginRelative(page, clock_ms);
  }, [](void* context, double ms) {
    auto& owner = *static_cast<BrowsingContext*>(context);
    JS::RootedObject page(owner.cx, owner.page);
    return owner.scheduling->ReduceRelative(page, ms);
  }, this);
  // Event init dictionary brands (docs/owners/INTERACTION.md): Element and
  // DOMException from Document Model, MediaStreamTrack from Web Media.
  interaction->SetBrandPort([](void* context, int brand, JS::HandleValue value, bool* matches) {
    auto& owner = *static_cast<BrowsingContext*>(context);
    *matches = false;
    if (!value.isObject()) return true;
    if (brand == 0) return owner.document->IsElementValue(value, matches);
    if (brand == 1) { *matches = web_media::IsMediaStreamTrack(&value.toObject()); return true; }
    JS::RootedValue data(owner.cx);
    JSObject* object = js::CheckedUnwrapStatic(&value.toObject());
    *matches = object && document_model::DerivedExceptionData(object, &data);
    return true;
  }, this);
  frames = &owner;
  environment->SetFrameCount(&FrameCount, document.get());
  environment->SetFrameWindowPort([](void* context, size_t index, JS::MutableHandleValue window) {
    return static_cast<document_model::Realm*>(context)->FrameWindowAt(index, window);
  }, document.get());
  pageFrames.count = &FrameCount;
  pageFrames.at = [](void* context, size_t index, JS::MutableHandleValue window) {
    return static_cast<document_model::Realm*>(context)->FrameWindowAt(index, window);
  };
  pageFrames.context = document.get();
  SetPageFrames(page, &pageFrames);
  SetPageContext(page, this);
  environment->SetWindowNamePort([](void* context, JS::HandleString name,
                                    JS::MutableHandleValue value) {
    return static_cast<document_model::Realm*>(context)->ResolveWindowName(name, value);
  }, document.get());
  environment->SetExceptionPort([](void* context, const char* name, const char* message) {
    return static_cast<document_model::Realm*>(context)->ThrowException(name, message);
  }, document.get());
  document->SetFrameLifecycle(&Frames::Create, &Frames::Discard, &Frames::Navigate, this);

  const auto& caps = CurrentCapabilities();
  auto runIfEager = [&](DomainId id) -> bool {
    return !caps.Eager(id) || EnsureDomain(id);
  };

  { PerfScope s("  security+audio");
    if (!runIfEager(DomainId::Security) || !runIfEager(DomainId::Audio)) return false;
  }
  { PerfScope s("  platform+workers");
    platform = std::make_unique<web_platform::Realm>(cx, page, *helpers, *interaction,
                                                     origin ? origin->platform.get() : nullptr);
    platform->SetFormFieldsPort([](void* context, JS::HandleObject form,
                                   JS::HandleValue submitter,
                                   std::vector<web_platform::FormField>* result) {
      auto& source = *static_cast<document_model::Realm*>(context);
      std::vector<document_model::FormField> fields;
      if (!source.FormFields(form, submitter, &fields)) return false;
      result->clear();
      result->reserve(fields.size());
      for (const auto& field : fields)
        result->push_back({field.name, field.value, field.emptyFile});
      return true;
    }, document.get());
    BindObjectUrlCreation(*this);
    if (!platform->Install()) return false;
    auto fileList = [](void* context, JS::HandleObject files, JS::MutableHandleObject result) {
      return static_cast<web_platform::Realm*>(context)->NewFileList(files, result);
    };
    document->SetFileListPort(fileList, platform.get());
    interaction->SetFileListPort(fileList, platform.get());
    if (!runIfEager(DomainId::Workers)) return false;
  }
  { PerfScope s("  crypto+trusted+geom+fonts");
    if (!runIfEager(DomainId::Crypto) ||
        !runIfEager(DomainId::TrustedTypes) ||
        !runIfEager(DomainId::Geometry) ||
        !runIfEager(DomainId::FontLoading)) return false;
  }
  { PerfScope s("  canvas+graphics");
    if (!runIfEager(DomainId::Canvas) || !runIfEager(DomainId::Graphics)) return false;
  }
  { PerfScope s("  styling");
    if (!runIfEager(DomainId::Styling)) return false;
  }
  { PerfScope s("  rtc+media+idb+gpu");
    if (!runIfEager(DomainId::Rtc) ||
        !runIfEager(DomainId::Media) ||
        !runIfEager(DomainId::IndexedDB) ||
        !runIfEager(DomainId::Gpu)) return false;
  }
  { PerfScope s("  perm..sw(13 domains)");
    if (!runIfEager(DomainId::Permissions) ||
        !runIfEager(DomainId::Geolocation) ||
        !runIfEager(DomainId::Speech) ||
        !runIfEager(DomainId::Broadcast) ||
        !runIfEager(DomainId::Messaging) ||
        !runIfEager(DomainId::Clipboard) ||
        !runIfEager(DomainId::Credentials) ||
        !runIfEager(DomainId::Locks) ||
        !runIfEager(DomainId::WakeLock) ||
        !runIfEager(DomainId::Midi) ||
        !runIfEager(DomainId::Gamepad) ||
        !runIfEager(DomainId::Animation) ||
        !runIfEager(DomainId::ServiceWorker)) return false;
  }
  { PerfScope s("  secure+observers");
    if (!InstallLazyPrototypeHooks(*this)) return false;
    if (!ConfigureSecureExposure(*this)) return false;
    if (!runIfEager(DomainId::Observers)) return false;
  }
  return true;
}
void Frames::SetLoadPort(LoadPort port, void* context) {
  load_ = port;
  loadContext_ = context;
}
void Frames::SetLoadHtmlPort(LoadHtmlPort port, void* context) {
  loadHtml_ = port;
  loadHtmlContext_ = context;
}
void Frames::SetBlankPort(BlankPort port, void* context) {
  blank_ = port;
  blankContext_ = context;
}
void Frames::SetSchedulingPort(SchedulingPort port, void* context) {
  scheduling_ = port;
  schedulingContext_ = context;
}
void Frames::SetResourcePort(ResourcePort port, void* context) {
  resource_ = port;
  resourceContext_ = context;
}
void Frames::SetRetirePort(RetirePort port, void* context) {
  retire_ = port;
  retireContext_ = context;
}
void Frames::RetireUnder(BrowsingContext& top) {
  for (const auto& child : children_)
    if (child->parent == &top) { Retire(&top); return; }
}
bool Frames::LoadChild(BrowsingContext& parent, BrowsingContext& child,
                       const std::string& reference, bool* loaded) {
  *loaded = false;
  if (reference.empty() || !load_) return true;
  // The reference is resolved against the parent document's URL through the
  // one resource resolver, and only an absolute HTTP(S) target is fetched by
  // the one coordinator (same scheme rule as the top-level Location).
  JS::RootedValue href(cx_);
  if (!parent.environment->URL(&href) || !href.isString()) return true;
  JS::RootedString text(cx_, href.toString());
  std::string base, url;
  if (!ToUTF8(cx_, text, &base) || !resource_network::ResolveURL(base, reference, &url))
    return true;
  const bool allowedScheme =
      url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0 ||
      url.rfind("blob:", 0) == 0 || url.rfind("data:", 0) == 0;
  if (!allowedScheme) return true;
  if (CurrentCapabilities().ShouldBlockRequest("iframe", url)) return true;
  *loaded = true;
  if (!load_(loadContext_, child, url)) {
    // A child document that cannot load does not break the document that
    // inserted the frame; the pending failure is dropped here (Firefox
    // reports it as an `error` event on the element, recorded in D8).
    JS_ClearPendingException(cx_);
  }
  return true;
}
bool Frames::LoadChildHtml(BrowsingContext& child, const std::string& html) {
  if (!loadHtml_) return true;
  if (!loadHtml_(loadHtmlContext_, child, html)) {
    // An inline document is produced by the same coordinator; a failure in it
    // must not break the document that inserted the frame.
    JS_ClearPendingException(cx_);
  }
  return true;
}
bool Frames::CompleteBlank(BrowsingContext& child) {
  if (blank_ && !blank_(blankContext_, child)) JS_ClearPendingException(cx_);
  return true;
}
bool Frames::Live(const BrowsingContext& context) const {
  for (const auto& child : children_)
    if (child.get() == &context) return true;
  return false;
}
bool Frames::LoadEventsPending(const BrowsingContext& parent,
                               bool (*pending)(void*, JS::HandleObject), void* context) const {
  for (const auto& child : children_)
    if (child->parent == &parent && child->loadCompletion &&
        pending(context, child->loadCompletion)) return true;
  return false;
}
void Frames::UnbindResourceCallbacks() {
  for (const auto& child:children_)
    if (child->resources) {
      child->resources->SetCallbackEntryPort(nullptr,nullptr);
      child->resources->SetKeepaliveTaskPort(nullptr,nullptr);
    }
  for (const auto& child:retired_)
    if (child->resources) {
      child->resources->SetCallbackEntryPort(nullptr,nullptr);
      child->resources->SetKeepaliveTaskPort(nullptr,nullptr);
    }
}
Frames::~Frames() {
  // Youngest first: a nested frame drops before the frame whose environment
  // and document it was created against.
  while (!children_.empty()) children_.pop_back();
  while (!retired_.empty()) retired_.pop_back();
}
BrowsingContext* Frames::FindDocument(const document_model::Realm& document) const {
  for (const auto& context : children_)
    if (context->document.get() == &document) return context.get();
  for (const auto& context : retired_)
    if (context->document.get() == &document) return context.get();
  return nullptr;
}
BrowsingContext* Frames::FindFrame(const BrowsingContext& parent,
                                   document_model::NodeKey key) const {
  for (const auto& context : children_)
    if (context->parent == &parent && SameNode(context->frame_element, key))
      return context.get();
  return nullptr;
}
std::vector<BrowsingContext*> Frames::DirectChildren(const BrowsingContext& parent) const {
  std::vector<BrowsingContext*> out;
  for (const auto& context : children_)
    if (context->parent == &parent) out.push_back(context.get());
  return out;
}
bool Frames::DescendsFrom(const BrowsingContext* child, const BrowsingContext* ancestor) {
  for (const BrowsingContext* cursor = child; cursor; cursor = cursor->parent)
    if (cursor == ancestor) return true;
  return false;
}
bool Frames::Create(void* context, JS::HandleObject element, document_model::NodeKey key,
                    JS::MutableHandleObject window, JS::MutableHandleObject document) {
  auto& parent = *static_cast<BrowsingContext*>(context);
  Frames& self = *parent.frames;
  JSContext* cx = self.cx_;
  {  // the parent's window[i] properties follow its new child list
    JS::RootedObject parentPage(cx, parent.page);
    if (!InvalidatePageFrames(cx, parentPage)) return false;
  }
  // A repeated notice for the same connected element returns the context it
  // already has; only a re-insertion after retirement builds a new one.
  for (const auto& existing : self.children_) {
    if (existing->parent != &parent) continue;
    if (!SameNode(existing->frame_element, key)) continue;
    window.set(existing->page);
    document.set(existing->document->document());
    return !!document.get();
  }
  if (self.children_.size() >= kLimit) {
    JS_ReportErrorASCII(cx, "iframe browsing context limit exceeded");
    return false;
  }
  JS::RootedObject global(cx, CreatePage(cx, parent.page));
  if (!global) return false;
  auto child = std::make_unique<BrowsingContext>(cx, global);
  child->parent = &parent;
  child->frame_element = key;
  if (!child->Begin(&parent, element) || !child->Finish(self)) return false;
  {
    bool opaqueOrigin = false, blockScripts = false;
    if (!FrameSandbox(parent, element, &opaqueOrigin, &blockScripts)) return false;
    child->environment->SetSandbox(opaqueOrigin, blockScripts);
  }
  if (child->observers && parent.observers) child->observers->CopyPortsFrom(*parent.observers);
  // The child realm runs its own timers/rAF/microtasks on this Context's one
  // clock and queues, and its own fetch/XHR/Headers/Storage over this Context's
  // one resource catalog and NetLog; both install before any child script can
  // run, because the first load follows within the same structural change.
  if (self.scheduling_ && !self.scheduling_(self.schedulingContext_, *child)) return false;
  if (self.resource_ && !self.resource_(self.resourceContext_, *child)) return false;
  child->document->CopyScriptPortFrom(*parent.document);
  child->document->CopyFormPortsFrom(*parent.document);
  // Child Location writes share the existing asynchronous frame-load path.
  // Keep the live-context identity as the port target: a held Window belonging
  // to a removed frame must not load into a later frame or the top-level page.
  child->environment->SetNavigatePort([](void* context, const char* url, bool, bool) {
    auto& target = *static_cast<BrowsingContext*>(context);
    Frames& frames = *target.frames;
    if (!frames.Live(target)) return true;
    if (!frames.load_) {
      JS_ReportErrorASCII(target.cx, "frame navigation requires the runtime coordinator");
      return false;
    }
    return frames.load_(frames.loadContext_, target, url ? url : "");
  }, child.get());
  child->environment->SetHashChangePort([](void* context, JS::HandleObject window,
                                         const char* oldURL, const char* newURL) {
    return static_cast<interaction::Realm*>(context)->FireHashChange(window, oldURL, newURL);
  }, child->interaction.get());
  JS::RootedObject content(cx, child->document->document());
  if (!content) return false;
  // Assembly only: the structure notice links the element to this context and
  // then runs the first load through Navigate, so `srcdoc`/`src` already on the
  // element at insertion and later changes share one reader.
  self.children_.push_back(std::move(child));
  window.set(global);
  document.set(content);
  return true;
}
bool Frames::Navigate(void* context, JS::HandleObject element, document_model::NodeKey key,
                      bool initial) {
  auto& parent = *static_cast<BrowsingContext*>(context);
  Frames& self = *parent.frames;
  for (const auto& child : self.children_) {
    if (child->parent != &parent || !SameNode(child->frame_element, key)) continue;
    // Each branch returns before a load can grow children_.
    BrowsingContext& target = *child;
    {
      bool opaqueOrigin = false, blockScripts = false;
      if (!FrameSandbox(parent, element, &opaqueOrigin, &blockScripts)) return false;
      target.environment->SetSandbox(opaqueOrigin, blockScripts);
    }
    std::string srcdoc;
    bool inline_document = false;
    if (!FrameSrcdoc(parent, element, &srcdoc, &inline_document)) return false;
    if (inline_document) return self.LoadChildHtml(target, srcdoc);
    std::string reference;
    bool loaded = false;
    if (!FrameSource(parent, element, &reference) ||
        !self.LoadChild(parent, target, reference, &loaded)) return false;
    // A first load without a target keeps the about:blank document, which
    // completes during insertion (Firefox fires the element `load` there).
    return loaded || !initial || self.CompleteBlank(target);
  }
  return true;
}
void Frames::Discard(void* context, document_model::NodeKey key) {
  auto& parent = *static_cast<BrowsingContext*>(context);
  Frames& self = *parent.frames;
  BrowsingContext* target = nullptr;
  for (const auto& child : self.children_)
    if (child->parent == &parent && SameNode(child->frame_element, key))
      target = child.get();
  {
    JS::RootedObject parentPage(self.cx_, parent.page);
    if (!InvalidatePageFrames(self.cx_, parentPage)) JS_ClearPendingException(self.cx_);
  }
  if (!target) return;
  // The whole frame subtree goes with it: a nested document stays connected in
  // its own tree, so its context is retired here instead of by its own realm.
  self.Retire(target);
}
void Frames::Retire(const BrowsingContext* ancestor) {
  std::vector<std::unique_ptr<BrowsingContext>> kept;
  kept.reserve(children_.size());
  for (auto& child : children_) {
    if (DescendsFrom(child.get(), ancestor)) {
      child->interaction->RetireCloseWatchers();
      if (child->workers) child->workers->Stop();
      child->document->SetScriptPort(nullptr,nullptr);
      child->document->SetFormPorts(nullptr,nullptr,nullptr);
      child->document->RetireImageLoads();
      child->platform->ClearDocumentUrls();
      child->environment->RetireMessages();
      if (child->messaging) child->messaging->Retire();
      child->environment->SetViewportPort(nullptr, nullptr);
      if (retire_) retire_(retireContext_, *child);
      retired_.push_back(std::move(child));
    }
    else kept.push_back(std::move(child));
  }
  children_ = std::move(kept);
}
}



