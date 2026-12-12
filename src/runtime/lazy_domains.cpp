#include "runtime/lazy_domains.h"
#include "runtime/browsing_context.h"
#include "runtime/capabilities.h"
#include "jsapi.h"
#include "jsfriendapi.h"
#include "js/CallAndConstruct.h"
#include "js/PropertyAndElement.h"
#include "js/PropertyDescriptor.h"
#include "js/Realm.h"
#include <unordered_map>

namespace ruyijs {
namespace {

constexpr const char* kAudioGlobals[] = {
    "AnalyserNode", "AudioBuffer", "AudioBufferSourceNode", "AudioContext",
    "AudioDestinationNode", "AudioListener", "AudioNode", "AudioParam",
    "AudioParamMap", "AudioScheduledSourceNode", "AudioWorklet", "AudioWorkletNode",
    "BaseAudioContext", "BiquadFilterNode", "ChannelMergerNode", "ChannelSplitterNode",
    "ConstantSourceNode", "ConvolverNode", "DelayNode", "DynamicsCompressorNode",
    "GainNode", "IIRFilterNode", "MediaElementAudioSourceNode",
    "MediaStreamAudioDestinationNode", "MediaStreamAudioSourceNode",
    "MediaStreamTrackAudioSourceNode", "OfflineAudioContext", "OscillatorNode",
    "PannerNode", "PeriodicWave", "ScriptProcessorNode", "StereoPannerNode",
    "WaveShaperNode", "Worklet",
};
constexpr const char* kTrustedTypesGlobals[] = {
    "TrustedHTML", "TrustedScript", "TrustedScriptURL",
    "TrustedTypePolicy", "TrustedTypePolicyFactory", "trustedTypes",
};
constexpr const char* kGraphicsGlobals[] = {
    "WebGL2RenderingContext", "WebGLActiveInfo", "WebGLBuffer", "WebGLContextEvent",
    "WebGLFramebuffer", "WebGLProgram", "WebGLQuery", "WebGLRenderbuffer",
    "WebGLRenderingContext", "WebGLSampler", "WebGLShader",
    "WebGLShaderPrecisionFormat", "WebGLSync", "WebGLTexture",
    "WebGLTransformFeedback", "WebGLUniformLocation", "WebGLVertexArrayObject",
};
constexpr const char* kRtcGlobals[] = {
    "RTCCertificate", "RTCDTMFSender", "RTCDataChannel", "RTCDtlsTransport",
    "RTCEncodedAudioFrame", "RTCEncodedVideoFrame", "RTCError", "RTCIceCandidate",
    "RTCIceCandidatePair", "RTCIceTransport", "RTCPeerConnection", "RTCRtpReceiver",
    "RTCRtpScriptTransform", "RTCRtpSender", "RTCRtpTransceiver", "RTCSctpTransport",
    "RTCSessionDescription", "RTCStatsReport",
};
constexpr const char* kIndexedDBGlobals[] = {
    "IDBCursor", "IDBCursorWithValue", "IDBDatabase", "IDBFactory", "IDBIndex",
    "IDBKeyRange", "IDBObjectStore", "IDBOpenDBRequest", "IDBRecord",
    "IDBRequest", "IDBTransaction", "indexedDB",
};
constexpr const char* kGpuGlobals[] = {
    "GPU", "GPUAdapter", "GPUAdapterInfo", "GPUBindGroup", "GPUBindGroupLayout",
    "GPUBuffer", "GPUBufferUsage", "GPUCanvasContext", "GPUColorWrite",
    "GPUCommandBuffer", "GPUCommandEncoder", "GPUCompilationInfo",
    "GPUCompilationMessage", "GPUComputePassEncoder", "GPUComputePipeline",
    "GPUDevice", "GPUDeviceLostInfo", "GPUError", "GPUExternalTexture",
    "GPUInternalError", "GPUMapMode", "GPUOutOfMemoryError", "GPUPipelineError",
    "GPUPipelineLayout", "GPUQuerySet", "GPUQueue", "GPURenderBundle",
    "GPURenderBundleEncoder", "GPURenderPassEncoder", "GPURenderPipeline",
    "GPUSampler", "GPUShaderModule", "GPUShaderStage", "GPUSupportedFeatures",
    "GPUSupportedLimits", "GPUTexture", "GPUTextureUsage", "GPUTextureView",
    "GPUValidationError", "WGSLLanguageFeatures",
};
constexpr const char* kPermissionsGlobals[] = {
    "Notification", "PermissionStatus", "Permissions",
};
constexpr const char* kGeolocationGlobals[] = {
    "Geolocation", "GeolocationCoordinates", "GeolocationPosition",
    "GeolocationPositionError",
};
constexpr const char* kSpeechGlobals[] = {
    "SpeechGrammar", "SpeechGrammarList", "SpeechRecognition",
    "SpeechRecognitionAlternative", "SpeechRecognitionErrorEvent",
    "SpeechRecognitionEvent", "SpeechRecognitionPhrase", "SpeechRecognitionResult",
    "SpeechRecognitionResultList", "SpeechSynthesis", "SpeechSynthesisUtterance",
    "SpeechSynthesisVoice", "speechSynthesis", "webkitSpeechGrammar",
    "webkitSpeechGrammarList", "webkitSpeechRecognition",
};
constexpr const char* kBroadcastGlobals[] = {"BroadcastChannel"};
constexpr const char* kClipboardGlobals[] = {"Clipboard", "ClipboardItem"};
constexpr const char* kCredentialsGlobals[] = {
    "AuthenticatorAssertionResponse", "AuthenticatorAttestationResponse",
    "AuthenticatorResponse", "Credential", "CredentialsContainer",
    "NavigatorLogin", "PublicKeyCredential",
};
constexpr const char* kLocksGlobals[] = {"Lock", "LockManager"};
constexpr const char* kWakeLockGlobals[] = {"WakeLock", "WakeLockSentinel"};
constexpr const char* kMidiGlobals[] = {
    "MIDIAccess", "MIDIInput", "MIDIInputMap", "MIDIOutput",
    "MIDIOutputMap", "MIDIPort",
};
constexpr const char* kGamepadGlobals[] = {
    "Gamepad", "GamepadButton", "GamepadHapticActuator", "GamepadPose",
};
constexpr const char* kAnimationGlobals[] = {
    "Animation", "AnimationEffect", "AnimationTimeline", "CSSAnimation",
    "CSSTransition", "DocumentTimeline", "KeyframeEffect",
};
constexpr const char* kServiceWorkerGlobals[] = {
    "CookieStoreManager", "NavigationPreloadManager", "PushManager",
    "PushSubscription", "PushSubscriptionOptions", "ServiceWorker",
    "ServiceWorkerContainer", "ServiceWorkerRegistration",
};

struct DomainGlobalsEntry {
  DomainId id;
  const char* const* names;
  size_t count;
};

constexpr DomainGlobalsEntry kAllLazyDomains[] = {
    {DomainId::Audio, kAudioGlobals, std::size(kAudioGlobals)},
    {DomainId::TrustedTypes, kTrustedTypesGlobals, std::size(kTrustedTypesGlobals)},
    {DomainId::Graphics, kGraphicsGlobals, std::size(kGraphicsGlobals)},
    {DomainId::Rtc, kRtcGlobals, std::size(kRtcGlobals)},
    {DomainId::IndexedDB, kIndexedDBGlobals, std::size(kIndexedDBGlobals)},
    {DomainId::Gpu, kGpuGlobals, std::size(kGpuGlobals)},
    {DomainId::Permissions, kPermissionsGlobals, std::size(kPermissionsGlobals)},
    {DomainId::Geolocation, kGeolocationGlobals, std::size(kGeolocationGlobals)},
    {DomainId::Speech, kSpeechGlobals, std::size(kSpeechGlobals)},
    {DomainId::Broadcast, kBroadcastGlobals, std::size(kBroadcastGlobals)},
    {DomainId::Clipboard, kClipboardGlobals, std::size(kClipboardGlobals)},
    {DomainId::Credentials, kCredentialsGlobals, std::size(kCredentialsGlobals)},
    {DomainId::Locks, kLocksGlobals, std::size(kLocksGlobals)},
    {DomainId::WakeLock, kWakeLockGlobals, std::size(kWakeLockGlobals)},
    {DomainId::Midi, kMidiGlobals, std::size(kMidiGlobals)},
    {DomainId::Gamepad, kGamepadGlobals, std::size(kGamepadGlobals)},
    {DomainId::Animation, kAnimationGlobals, std::size(kAnimationGlobals)},
    {DomainId::ServiceWorker, kServiceWorkerGlobals, std::size(kServiceWorkerGlobals)},
};

enum class ProtoKind : uint8_t { Navigator, Document, Element };

struct LazyProtoHook {
  DomainId domain;
  ProtoKind target;
  const char* prop;
  const char* fnName;
  unsigned length;
  bool isAccessor;
  bool secureOnly;
};

constexpr LazyProtoHook kProtoHooks[] = {
    {DomainId::Gpu,           ProtoKind::Navigator, "gpu",               "get gpu",           0, true,  true},
    {DomainId::Permissions,   ProtoKind::Navigator, "permissions",       "get permissions",   0, true,  false},
    {DomainId::Geolocation,   ProtoKind::Navigator, "geolocation",       "get geolocation",   0, true,  false},
    {DomainId::Clipboard,     ProtoKind::Navigator, "clipboard",         "get clipboard",     0, true,  true},
    {DomainId::Credentials,   ProtoKind::Navigator, "credentials",       "get credentials",   0, true,  true},
    {DomainId::Credentials,   ProtoKind::Navigator, "login",             "get login",         0, true,  true},
    {DomainId::Locks,         ProtoKind::Navigator, "locks",             "get locks",         0, true,  true},
    {DomainId::WakeLock,      ProtoKind::Navigator, "wakeLock",          "get wakeLock",      0, true,  true},
    {DomainId::Midi,          ProtoKind::Navigator, "requestMIDIAccess", "requestMIDIAccess", 0, false, true},
    {DomainId::ServiceWorker, ProtoKind::Navigator, "serviceWorker",     "get serviceWorker", 0, true,  true},
    {DomainId::Animation,     ProtoKind::Document,  "getAnimations",     "getAnimations",     0, false, false},
    {DomainId::Animation,     ProtoKind::Document,  "timeline",          "get timeline",      0, true,  false},
    {DomainId::Animation,     ProtoKind::Element,   "animate",           "animate",           1, false, false},
    {DomainId::Animation,     ProtoKind::Element,   "getAnimations",     "getAnimations",     0, false, false},
};

JSObject* TargetProto(BrowsingContext& ctx, ProtoKind kind) {
  switch (kind) {
    case ProtoKind::Navigator: return ctx.environment->navigatorPrototype();
    case ProtoKind::Document:  return ctx.document->animationDocumentPrototype();
    case ProtoKind::Element:   return ctx.document->elementPrototype();
  }
  return nullptr;
}

bool LazyHookInvoke(JSContext* cx, unsigned argc, JS::Value* vp) {
  JS::CallArgs args = JS::CallArgsFromVp(argc, vp);
  JSObject* callee = &args.callee();
  auto* ctx = static_cast<BrowsingContext*>(js::GetFunctionNativeReserved(callee, 0).toPrivate());
  const int32_t hookIdx = js::GetFunctionNativeReserved(callee, 1).toInt32();
  if (!ctx || hookIdx < 0 || size_t(hookIdx) >= std::size(kProtoHooks)) {
    JS_ReportErrorASCII(cx, "Detached lazy capability hook");
    return false;
  }
  const LazyProtoHook& hook = kProtoHooks[hookIdx];
  if (!ctx->EnsureDomain(hook.domain)) return false;

  JS::RootedObject proto(cx, TargetProto(*ctx, hook.target));
  if (!proto) return false;
  JS::Rooted<mozilla::Maybe<JS::PropertyDescriptor>> desc(cx);
  if (!JS_GetOwnPropertyDescriptor(cx, proto, hook.prop, &desc)) return false;
  if (desc.isNothing()) {
    args.rval().setUndefined();
    return true;
  }
  JS::RootedValue fnVal(cx);
  if (hook.isAccessor) {
    if (!desc->isAccessorDescriptor() || !desc->getter()) {
      args.rval().setUndefined();
      return true;
    }
    fnVal.setObject(*desc->getter());
  } else {
    if (!desc->hasValue() || !desc->value().isObject()) {
      args.rval().setUndefined();
      return true;
    }
    fnVal.set(desc->value());
  }
  return JS::Call(cx, args.thisv(), fnVal, args, args.rval());
}

bool DefineHook(BrowsingContext& ctx, size_t hookIdx) {
  const LazyProtoHook& hook = kProtoHooks[hookIdx];
  JSContext* cx = ctx.cx;
  JS::RootedObject proto(cx, TargetProto(ctx, hook.target));
  if (!proto) return true;
  JS::RootedFunction fn(cx, js::NewFunctionWithReserved(cx, LazyHookInvoke, hook.length, 0, hook.fnName));
  if (!fn) return false;
  JS::RootedObject fnObj(cx, JS_GetFunctionObject(fn));
  js::SetFunctionNativeReserved(fnObj, 0, JS::PrivateValue(&ctx));
  js::SetFunctionNativeReserved(fnObj, 1, JS::Int32Value(int32_t(hookIdx)));
  if (hook.isAccessor) {
    JS::RootedObject setter(cx);
    return JS_DefineProperty(cx, proto, hook.prop, fnObj, setter, JSPROP_ENUMERATE);
  }
  JS::RootedValue val(cx, JS::ObjectValue(*fnObj));
  return JS_DefineProperty(cx, proto, hook.prop, val, JSPROP_ENUMERATE);
}

bool DeleteHook(BrowsingContext& ctx, size_t hookIdx) {
  const LazyProtoHook& hook = kProtoHooks[hookIdx];
  JSContext* cx = ctx.cx;
  JS::RootedObject proto(cx, TargetProto(ctx, hook.target));
  if (!proto) return true;
  bool found = false;
  if (!JS_HasOwnProperty(cx, proto, hook.prop, &found)) return false;
  if (!found) return true;
  JS::ObjectOpResult ignored;
  return JS_DeleteProperty(cx, proto, hook.prop, ignored);
}

}  // namespace

bool LookupLazyGlobalDomain(std::string_view name, DomainId* out) {
  static const auto table = [] {
    std::unordered_map<std::string_view, DomainId> map;
    map.reserve(512);
    for (const auto& entry : kAllLazyDomains) {
      for (size_t i = 0; i < entry.count; ++i) {
        map.emplace(entry.names[i], entry.id);
      }
    }
    return map;
  }();
  auto found = table.find(name);
  if (found == table.end()) return false;
  *out = found->second;
  return true;
}

const char* const* LazyDomainGlobals(DomainId id, size_t* count) {
  for (const auto& entry : kAllLazyDomains) {
    if (entry.id == id) {
      *count = entry.count;
      return entry.names;
    }
  }
  *count = 0;
  return nullptr;
}

bool InstallLazyPrototypeHooks(BrowsingContext& context) {
  const auto& caps = CurrentCapabilities();
  if (!caps.AnyLazy()) return true;
  JSAutoRealm realm(context.cx, context.page);
  for (size_t i = 0; i < std::size(kProtoHooks); ++i) {
    const auto& hook = kProtoHooks[i];
    if (!caps.Lazy(hook.domain) || context.DomainInstalled(hook.domain)) continue;
    if (!DefineHook(context, i)) return false;
  }
  return true;
}

bool SyncLazySecureHooks(BrowsingContext& context) {
  const auto& caps = CurrentCapabilities();
  if (!caps.AnyLazy()) return true;
  JSAutoRealm realm(context.cx, context.page);
  JS::RootedValue secure(context.cx);
  if (!JS_GetProperty(context.cx, context.page, "isSecureContext", &secure)) return false;
  const bool isSecure = secure.isTrue();
  for (size_t i = 0; i < std::size(kProtoHooks); ++i) {
    const auto& hook = kProtoHooks[i];
    if (!hook.secureOnly || !caps.Lazy(hook.domain) || context.DomainInstalled(hook.domain)) continue;
    if (isSecure) {
      JS::RootedObject proto(context.cx, TargetProto(context, hook.target));
      bool has = false;
      if (!proto || !JS_HasOwnProperty(context.cx, proto, hook.prop, &has)) return false;
      if (!has && !DefineHook(context, i)) return false;
    } else {
      if (!DeleteHook(context, i)) return false;
    }
  }
  return true;
}

bool ClearLazyPrototypeHooksFor(BrowsingContext& context, DomainId id) {
  if (!CurrentCapabilities().Lazy(id)) return true;
  JSAutoRealm realm(context.cx, context.page);
  for (size_t i = 0; i < std::size(kProtoHooks); ++i) {
    if (kProtoHooks[i].domain == id) {
      if (!DeleteHook(context, i)) return false;
    }
  }
  return true;
}

bool IsLazyGlobalSecureOnly(DomainId id, std::string_view name) {
  switch (id) {
    case DomainId::Gpu:
    case DomainId::Clipboard:
    case DomainId::Credentials:
    case DomainId::Locks:
    case DomainId::WakeLock:
    case DomainId::Midi:
    case DomainId::ServiceWorker:
      return true;
    case DomainId::Geolocation:
      return name == "GeolocationCoordinates" || name == "GeolocationPosition";
    default:
      return false;
  }
}

bool AppendLazyEnumeratedGlobals(JSContext* cx, BrowsingContext& context,
                                 JS::HandleObject page,
                                 JS::MutableHandleIdVector properties,
                                 bool enumerableOnly) {
  const auto& caps = CurrentCapabilities();
  if (!caps.AnyLazy()) return true;

  if (enumerableOnly) {
    // Only these three lazy-domain globals are enumerable on Window
    // (none of them are [SecureContext]-only).
    struct EnumEntry {
      DomainId domain;
      const char* name;
    };
    static constexpr EnumEntry kEnumerableGlobals[] = {
        {DomainId::TrustedTypes, "trustedTypes"},
        {DomainId::IndexedDB, "indexedDB"},
        {DomainId::Speech, "speechSynthesis"},
    };
    for (const auto& item : kEnumerableGlobals) {
      if (!caps.Lazy(item.domain) || context.DomainInstalled(item.domain)) continue;
      JS::RootedString atom(cx, JS_AtomizeAndPinString(cx, item.name));
      if (!atom || !properties.append(JS::PropertyKey::fromPinnedString(atom))) return false;
    }
    return true;
  }

  bool isSecure = false;
  {
    struct Guard {
      bool& flag;
      bool prev;
      explicit Guard(bool& f) : flag(f), prev(f) { flag = true; }
      ~Guard() { flag = prev; }
    } guard(context.lazyEnumerateGuard);
    JS::RootedValue secure(cx);
    if (!JS_GetProperty(cx, page, "isSecureContext", &secure)) return false;
    isSecure = secure.isTrue();
  }

  for (const auto& entry : kAllLazyDomains) {
    if (!caps.Lazy(entry.id) || context.DomainInstalled(entry.id)) continue;
    if (!isSecure) {
      switch (entry.id) {
        case DomainId::Gpu:
        case DomainId::Clipboard:
        case DomainId::Credentials:
        case DomainId::Locks:
        case DomainId::WakeLock:
        case DomainId::Midi:
        case DomainId::ServiceWorker:
          continue;
        default:
          break;
      }
    }
    for (size_t i = 0; i < entry.count; ++i) {
      const char* name = entry.names[i];
      if (!isSecure && entry.id == DomainId::Geolocation &&
          IsLazyGlobalSecureOnly(entry.id, name)) {
        continue;
      }
      JS::RootedString atom(cx, JS_AtomizeAndPinString(cx, name));
      if (!atom || !properties.append(JS::PropertyKey::fromPinnedString(atom))) return false;
    }
  }
  return true;
}

}  // namespace ruyijs
