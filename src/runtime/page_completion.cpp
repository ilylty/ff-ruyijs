// Document load completion on the original Scheduling queue (PAGE_LOAD owner).
#include "runtime/page_load.h"
#include "runtime/browsing_context.h"
#include "runtime/exception_capture.h"
#include "document_model/realm.h"
#include "interaction/realm.h"
#include "execution_scheduling/realm.h"
#include "jsapi.h"
#include "jsfriendapi.h"
#include "js/CallArgs.h"
#include "js/Object.h"
#include "js/Realm.h"
#include <chrono>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ruyijs {
namespace {
constexpr uint32_t kMaxFrameNavigationDepth = 8;
double NowQpcMs() {
#ifdef _WIN32
  LARGE_INTEGER counter{}, frequency{};
  QueryPerformanceCounter(&counter);
  QueryPerformanceFrequency(&frequency);
  return double(counter.QuadPart) * 1000 / double(frequency.QuadPart);
#else
  return std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
// A frame navigation task uses the same shape (Url/FetchId set), so the
// parent's completion reads it as the child's pending token through
// CompletionPending.
enum Slot { Loader, Page, Document, Generation, Frame, Done, Callback, Url, FetchId, Count };
const JSClass kCompletion = {"Document completion task", JSCLASS_HAS_RESERVED_SLOTS(Count)};
bool CompletionPending(JSContext* cx, JS::HandleObject task, execution_scheduling::Realm& scheduling) {
  if (JS::GetReservedSlot(task, Done).toBoolean()) return false;
  auto& document = *static_cast<document_model::Realm*>(
      JS::GetReservedSlot(task, Document).toPrivate());
  JS::RootedObject page(cx, &JS::GetReservedSlot(task, Page).toObject());
  return document.ScriptGeneration() == uint64_t(JS::GetReservedSlot(task, Generation).toNumber()) &&
         !scheduling.Retired(page);
}
}
bool PageLoad::QueueCompletion(Owners& owners, bool frame, JS::MutableHandleObject result) {
  auto* cx = owners.cx;
  JS::RootedObject task(cx, JS_NewObjectWithGivenProto(cx, &kCompletion, nullptr));
  JS::RootedFunction fn(cx, js::NewFunctionWithReserved(cx, DeliverCompletion, 0, 0,
                                                      "Document completion task"));
  if (!task || !fn) return false;
  JS::RootedObject callback(cx, JS_GetFunctionObject(fn));
  JS::SetReservedSlot(task, Loader, JS::PrivateValue(this));
  JS::SetReservedSlot(task, Page, JS::ObjectValue(*owners.page));
  JS::SetReservedSlot(task, Document, JS::PrivateValue(&owners.document));
  JS::SetReservedSlot(task, Generation, JS::DoubleValue(owners.document.ScriptGeneration()));
  JS::SetReservedSlot(task, Frame, JS::BooleanValue(frame));
  JS::SetReservedSlot(task, Done, JS::BooleanValue(false));
  JS::SetReservedSlot(task, Callback, JS::ObjectValue(*callback));
  JS::SetReservedSlot(task, FetchId, JS::DoubleValue(0));
  js::SetFunctionNativeReserved(callback, 0, JS::ObjectValue(*task));
  if (!scheduling_.PostTask(callback)) return false;
  if (auto* context = Find(owners.document)) context->loadCompletion = task;
  result.set(task);
  return true;
}
bool PageLoad::DeliverCompletion(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject task(cx, &js::GetFunctionNativeReserved(&args.callee(), 0).toObject());
  args.rval().setUndefined();
  auto& loader = *static_cast<PageLoad*>(JS::GetReservedSlot(task, Loader).toPrivate());
  return loader.Complete(task);
}
bool PageLoad::Complete(JS::HandleObject task) {
  if (!CompletionPending(cx_, task, scheduling_)) return true;
  auto& document = *static_cast<document_model::Realm*>(
      JS::GetReservedSlot(task, Document).toPrivate());
  auto* target = Find(document);
  if (!target) return true;
  auto pending = [](void* context, JS::HandleObject candidate) {
    auto& loader = *static_cast<PageLoad*>(context);
    return CompletionPending(loader.cx_, candidate, loader.scheduling_);
  };
  auto waitForChildFrames = [&](bool* deferred) -> bool {
    *deferred = false;
    while (frames_.LoadEventsPending(*target, pending, this)) {
      if (!HasInFlightFrameFetch()) {
        JS::RootedObject callback(cx_, &JS::GetReservedSlot(task, Callback).toObject());
        *deferred = true;
        return scheduling_.PostTask(callback);
      }
      const auto step = scheduling_.RunExternalOrDueTask();
      if (!CompletionPending(cx_, task, scheduling_)) {
        *deferred = true;
        return true;
      }
      if (step == execution_scheduling::Realm::ExternalStep::TaskDue ||
          step == execution_scheduling::Realm::ExternalStep::Idle) {
        JS::RootedObject callback(cx_, &JS::GetReservedSlot(task, Callback).toObject());
        *deferred = true;
        return scheduling_.PostTask(callback);
      }
    }
    return true;
  };
  bool deferred = false;
  if (!waitForChildFrames(&deferred)) return false;
  if (deferred) return true;
  JS::RootedObject page(cx_, &JS::GetReservedSlot(task, Page).toObject());
  JSAutoRealm realm(cx_, page);
  Owners owners = OwnersOf(*target, page);
  const bool frame = JS::GetReservedSlot(task, Frame).toBoolean();
  // Existing image load blocking stays on the same external-completion port;
  // stylesheets in flight block the load event too (Firefox). Only the load
  // event waits: once another task falls due (a page timer), this task queues
  // itself behind it and the event loop runs it first (#31).
  auto* styling = target->styling.get();
  bool externalIdle = false;
  while ((!frame && document.ImageLoadsPending()) || (styling && styling->LoadsInFlight())) {
    const auto step = scheduling_.RunExternalOrDueTask();
    if (!CompletionPending(cx_, task, scheduling_)) return true;
    if (step == execution_scheduling::Realm::ExternalStep::Idle) { externalIdle = true; break; }
    if (step == execution_scheduling::Realm::ExternalStep::TaskDue) {
      JS::RootedObject callback(cx_, &JS::GetReservedSlot(task, Callback).toObject());
      return scheduling_.PostTask(callback);
    }
  }
  if (!CompletionPending(cx_, task, scheduling_)) return true;
  if (styling && styling->LoadsPending() && !(externalIdle && styling->LoadsInFlight())) {  // an arrived sheet's task runs first
    JS::RootedObject callback(cx_, &JS::GetReservedSlot(task, Callback).toObject());
    return scheduling_.PostTask(callback);
  }
  if (!waitForChildFrames(&deferred)) return false;
  if (deferred) return true;
  JS::SetReservedSlot(task, Done, JS::BooleanValue(true));
  const uint64_t generation = document.ScriptGeneration();
  JS::RootedObject object(cx_, document.document());
  if (!object || !Milestone(page, MilestoneKind::Complete) ||
      !document.SetReadyState(document_model::ReadyState::Complete) ||
      !owners.events.Fire(object, "readystatechange", false, false)) return false;
  if (document.ScriptGeneration() != generation || scheduling_.Retired(page)) return true;
  if (!Milestone(page, MilestoneKind::LoadStart) ||
      !owners.events.Fire(page, "load", false, false) ||
      !Milestone(page, MilestoneKind::LoadEnd)) return false;
  checkpoint_(cx_);
  if (JS_IsExceptionPending(cx_)) CaptureOperationFailure(cx_);
  return !frame || document.ScriptGeneration() != generation ||
         scheduling_.Retired(page) || FireFrameElementLoad(*target);
}
PageLoad::~PageLoad() {
  for (auto& [id, fetch] : frameFetches_) {
    fetch->loader = nullptr;
    if (fetch->source) resource_network::CancelAsyncHttp(fetch->source, fetch->ticket);
  }
  frameFetches_.clear();
}
void PageLoad::CancelFrameFetch(uint64_t id) noexcept {
  if (!id) return;
  auto it = frameFetches_.find(id);
  if (it == frameFetches_.end()) return;
  it->second->loader = nullptr;
  if (it->second->source) resource_network::CancelAsyncHttp(it->second->source, it->second->ticket);
  frameFetches_.erase(it);
}
bool PageLoad::HasInFlightFrameFetch() const noexcept {
  for (const auto& [id, fetch] : frameFetches_) {
    if (!fetch->done) return true;
  }
  return false;
}
void PageLoad::FinishFrameFetch(void* opaque, resource_network::AsyncHttpResult&& result) noexcept {
  auto& fetch = *static_cast<FrameFetch*>(opaque);
  if (!fetch.loader) return;
  PageLoad& loader = *fetch.loader;
  auto it = loader.frameFetches_.find(fetch.id);
  if (it == loader.frameFetches_.end()) return;
  fetch.done = true;
  if (result.outcome == resource_network::AsyncHttpOutcome::Http) {
    fetch.http = std::move(result.response);
  } else {
    fetch.http = {};
  }
  BrowsingContext* target = loader.Find(*fetch.document);
  if (!target || !loader.frames_.Live(*target) || !target->loadCompletion) {
    loader.frameFetches_.erase(it);
    return;
  }
  JSAutoRealm realm(loader.cx_, target->page);
  JS::RootedObject task(loader.cx_, target->loadCompletion);
  if (!CompletionPending(loader.cx_, task, loader.scheduling_) ||
      uint64_t(JS::GetReservedSlot(task, FetchId).toNumber()) != fetch.id) {
    loader.frameFetches_.erase(it);
    return;
  }
  JS::RootedObject callback(loader.cx_, &JS::GetReservedSlot(task, Callback).toObject());
  if (!loader.scheduling_.PostTask(callback)) {
    JS_ClearPendingException(loader.cx_);
    loader.frameFetches_.erase(it);
  }
}
bool PageLoad::QueueFrameLoad(BrowsingContext& target, const std::string& url) {
  JSAutoRealm realm(cx_, target.page);
  if (target.loadCompletion) {
    JS::RootedObject previous(cx_, target.loadCompletion);
    const uint64_t prevId = uint64_t(JS::GetReservedSlot(previous, FetchId).toNumber());
    CancelFrameFetch(prevId);
  }
  JS::RootedObject task(cx_, JS_NewObjectWithGivenProto(cx_, &kCompletion, nullptr));
  JS::RootedFunction fn(cx_, js::NewFunctionWithReserved(cx_, DeliverFrameLoad, 0, 0,
                                                       "Frame navigation task"));
  JS::RootedString href(cx_, JS_NewStringCopyUTF8N(cx_, JS::UTF8Chars(url.data(), url.size())));
  if (!task || !fn || !href) return false;
  JS::RootedObject callback(cx_, JS_GetFunctionObject(fn));
  JS::SetReservedSlot(task, Loader, JS::PrivateValue(this));
  JS::SetReservedSlot(task, Page, JS::ObjectValue(*target.page));
  JS::SetReservedSlot(task, Document, JS::PrivateValue(target.document.get()));
  JS::SetReservedSlot(task, Generation, JS::DoubleValue(target.document->ScriptGeneration()));
  JS::SetReservedSlot(task, Frame, JS::BooleanValue(true));
  JS::SetReservedSlot(task, Done, JS::BooleanValue(false));
  JS::SetReservedSlot(task, Callback, JS::ObjectValue(*callback));
  JS::SetReservedSlot(task, Url, JS::StringValue(href));
  JS::SetReservedSlot(task, FetchId, JS::DoubleValue(0));
  js::SetFunctionNativeReserved(callback, 0, JS::ObjectValue(*task));
  target.loadCompletion = task;
  // Fetch the iframe document asynchronously on the Context's AsyncHttp
  // transport so the parent document, sibling iframes, and other network
  // requests run in parallel instead of blocking the JS thread.
  if (depth_ < kMaxFrameNavigationDepth && transport_ && target.resources) {
    if (auto asyncSource = target.resources->AsyncSource()) {
      resource_network::HttpContext source;
      if (target.resources->Resources().ReadHttpContext(&source)) {
        resource_network::HttpOptions options;
        options.initiator = "iframe";
        options.navigation = true;
        options.source = source.source;
        options.site = source.site;
        const auto started = scheduling_.Inspect();
        auto fetch = std::make_shared<FrameFetch>();
        fetch->loader = this;
        fetch->document = target.document.get();
        fetch->id = ++nextFrameFetch_;
        fetch->url = url;
        fetch->origin = started.epoch + started.now;
        fetch->qpc = NowQpcMs();
        fetch->source = asyncSource;
        const std::string method = "GET";
        const std::string emptyBody;
        const resource_network::HeaderPairs emptyHeaders;
        frameFetches_[fetch->id] = fetch;
        if (resource_network::StartAsyncHttp(
                asyncSource,
                {method, url, emptyHeaders, emptyBody,
                 resource_network::RedirectMode::Follow, options},
                {fetch, FinishFrameFetch}, &fetch->ticket).code ==
            resource_network::ErrorCode::None) {
          JS::SetReservedSlot(task, FetchId, JS::DoubleValue(double(fetch->id)));
          return true;
        }
        frameFetches_.erase(fetch->id);
      }
    }
  }
  return scheduling_.PostTask(callback);
}
bool PageLoad::DeliverFrameLoad(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedObject task(cx, &js::GetFunctionNativeReserved(&args.callee(), 0).toObject());
  args.rval().setUndefined();
  auto& loader = *static_cast<PageLoad*>(JS::GetReservedSlot(task, Loader).toPrivate());
  return loader.RunFrameLoad(task);
}
bool PageLoad::RunFrameLoad(JS::HandleObject task) {
  if (!CompletionPending(cx_, task, scheduling_)) return true;
  auto& document = *static_cast<document_model::Realm*>(
      JS::GetReservedSlot(task, Document).toPrivate());
  // A later load of this frame replaced the token, or the frame was removed.
  BrowsingContext* target = Find(document);
  if (!target || !frames_.Live(*target) || target->loadCompletion.get() != task) return true;
  JS::SetReservedSlot(task, Done, JS::BooleanValue(true));
  const uint64_t fetchId = uint64_t(JS::GetReservedSlot(task, FetchId).toNumber());
  if (fetchId != 0) {
    auto it = frameFetches_.find(fetchId);
    if (it != frameFetches_.end()) {
      auto fetch = std::move(it->second);
      frameFetches_.erase(it);
      if (depth_ >= kMaxFrameNavigationDepth) {
        JS_ReportErrorASCII(cx_, "navigation nesting limit exceeded");
        JS_ClearPendingException(cx_);
        return true;
      }
      struct FrameDepth {
        uint32_t& count;
        explicit FrameDepth(uint32_t& c) : count(++c) {}
        ~FrameDepth() { --count; }
      } guard(depth_);
      if (!CommitFrameResponse(*target, fetch->url, fetch->http, fetch->origin, fetch->qpc))
        JS_ClearPendingException(cx_);
      return true;
    }
  }
  JS::RootedString href(cx_, JS::GetReservedSlot(task, Url).toString());
  std::string url;
  if (!ToUTF8(cx_, href, &url)) return false;
  // As before, a child document that cannot load does not fail the task queue
  // (Firefox reports an element `error`, D8).
  if (!LoadFrame(*target, url)) JS_ClearPendingException(cx_);
  return true;
}
bool PageLoad::WaitForCompletion(JS::HandleObject task) {
  // The handle keeps the task alive; the callback reads its current rooted address.
  struct WaitState { JSContext* cx; JS::HandleObject task;
    execution_scheduling::Realm& scheduling; } state{cx_, task, scheduling_};
  auto waiting = [](void* value) {
    auto& state = *static_cast<WaitState*>(value);
    return CompletionPending(state.cx, state.task, state.scheduling);
  };
  scheduling_.Drain(100000, waiting, &state);
  if (!waiting(&state)) return true;
  JS_ReportErrorASCII(cx_, "Document completion exceeded the task budget");
  return false;
}
}
