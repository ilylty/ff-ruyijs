#include "runtime/browsing_context.h"
#include "runtime/capabilities.h"
#include "runtime/lazy_domains.h"
#include "runtime/perf_trace.h"
#include "runtime/adopted_ports.h"
#include "runtime/style_notification_ports.h"
#include "runtime/geometry_ports.h"
#include "runtime/object_url_ports.h"
#include "runtime/navigator_ports.h"
#include "runtime/styling_tasks.h"
#include "runtime/styling_load_ports.h"
#include "runtime/worker_tasks.h"
#include "runtime/secure_exposure.h"
#include "runtime/interface_objects.h"
#include "runtime/binding_order.h"
#include "execution_scheduling/realm.h"
#include "web_styling/computed_source.h"
#include "document_model/exception.h"
#include "web_media/media_keys.h"
#include "web_media/realm.h"
#include "web_workers/state.h"
#include "jsapi.h"
#include "js/PropertyAndElement.h"

namespace ruyijs {
namespace {

bool StyleChain(void* context, JS::HandleObject element,
                std::vector<document_model::StyleFrame>* chain, bool* is_element) {
  return static_cast<document_model::Realm*>(context)->ReadStyleChain(element, chain, is_element);
}
bool StyleSheets(void* context, std::vector<document_model::StyleSheetSource>* out) {
  return static_cast<document_model::Realm*>(context)->ReadStyleSheets(out);
}
bool StyleRelation(void* context, JS::HandleObject element, uint64_t document, uint64_t key,
                   document_model::StyleRelationFrame* out) {
  return static_cast<document_model::Realm*>(context)->ReadStyleRelation(element, document, key, out);
}
bool CanvasElementCheck(void* context, JS::HandleObject element, bool* result) {
  std::vector<document_model::StyleFrame> chain;
  return static_cast<document_model::Realm*>(context)->ReadStyleChain(element, &chain, result);
}

// Lazy trampoline for canvas.getContext('webgl'/'webgl2') when Graphics is Lazy.
bool LazyWebGLContextPort(void* raw, JS::HandleObject canvas, JS::HandleString kind,
                          JS::MutableHandleValue out) {
  auto& owner = *static_cast<BrowsingContext*>(raw);
  if (!owner.EnsureDomain(DomainId::Graphics)) return false;
  if (!owner.graphics) {
    out.setNull();
    return true;
  }
  return web_graphics::ContextPort(owner.graphics->state(), canvas, kind, out);
}

void BindStylingToCanvas(BrowsingContext& owner) {
  if (!owner.canvas || !owner.styling) return;
  owner.canvas->SetLangPort([](void* context, JS::HandleObject element, std::string* lang) {
    auto& self = *static_cast<BrowsingContext*>(context);
    lang->clear();
    if (!self.styling) return true;
    JS::RootedObject target(self.cx, element);
    if (!target) {
      JSObject* doc = self.document->document();
      if (!doc) return true;
      JS::RootedValue value(self.cx, JS::ObjectValue(*doc));
      if (!self.document->SvgLengthRoot(value, &target)) return false;
      if (!target) return true;
    }
    web_styling::ComputedStyle style;
    if (!self.styling->ReadComputed(target, &style)) return false;
    for (const auto& entry : style.values)
      if (entry.first == "-x-lang") { *lang = entry.second; break; }
    return true;
  }, &owner);
}

void BindMediaCrossPorts(BrowsingContext& owner) {
  if (!owner.media) return;
  if (owner.canvas) {
    owner.canvas->SetCaptureStreamPort([](void* context, JS::HandleObject element, JS::MutableHandleObject stream) {
      return static_cast<web_media::Realm*>(context)->CaptureCanvas(element, stream);
    }, owner.media.get());
    owner.media->SetCanvasSizePort([](void* context, JS::HandleObject element, uint32_t* width, uint32_t* height) {
      return static_cast<web_canvas::Realm*>(context)->ElementSize(element, width, height);
    }, owner.canvas.get());
  }
  if (owner.rtc) {
    owner.rtc->SetRemoteTrackPort([](void* context, bool video, JS::MutableHandleObject track) {
      return static_cast<web_media::Realm*>(context)->NewRemoteTrack(video, track);
    }, owner.media.get());
  }
}

void BindMessagingCrossPorts(BrowsingContext& owner) {
  if (!owner.messaging) return;
  if (owner.audio) {
    owner.audio->SetChannelPort([](void* context, JS::MutableHandleObject first, JS::MutableHandleObject second) {
      return static_cast<web_messaging::Realm*>(context)->NewChannel(first, second);
    }, owner.messaging.get());
  }
  if (owner.workers) {
    owner.workers->SetMessagePortFactory([](void* context, uint32_t id) {
      return static_cast<web_messaging::Realm*>(context)->NewRemotePort(id);
    }, owner.messaging.get());
    owner.workers->SetMessagePortDeliver([](void* context, uint32_t id, JS::HandleValue value) {
      return static_cast<web_messaging::Realm*>(context)->DeliverRemote(id, value);
    }, owner.messaging.get());
    owner.workers->SetMessagePortClose([](void* context, uint32_t id) {
      static_cast<web_messaging::Realm*>(context)->CloseRemote(id);
    }, owner.messaging.get());
    owner.messaging->SetRemoteRelay(&web_workers::RelaySharedWindow, owner.workers->state());
    owner.messaging->SetRemoteClose(&web_workers::CloseSharedWindow, owner.workers->state());
  }
}

bool PostMaterializeFixup(BrowsingContext& owner, DomainId id, bool bulkMaterializing) {
  JS::RootedObject global(owner.cx, owner.page);
  // Apply secure exposure for the newly installed domain if applicable.
  switch (id) {
    case DomainId::Crypto:
      if (!web_crypto::ConfigureExposure(owner.cx, global)) return false;
      break;
    case DomainId::Geolocation:
      if (!web_geolocation::ConfigureExposure(owner.cx, global)) return false;
      break;
    case DomainId::Locks:
      if (owner.locks && !owner.locks->ConfigureExposure()) return false;
      break;
    case DomainId::Media:
      if (owner.media && !owner.media->ConfigureExposure()) return false;
      break;
    case DomainId::Gpu:
      if (owner.gpu && !owner.gpu->ConfigureExposure()) return false;
      break;
    case DomainId::WakeLock:
      if (owner.wakeLock && !owner.wakeLock->ConfigureExposure()) return false;
      break;
    case DomainId::Midi:
      if (owner.midi && !owner.midi->ConfigureExposure()) return false;
      break;
    case DomainId::ServiceWorker:
      if (owner.serviceWorker && !owner.serviceWorker->ConfigureExposure()) return false;
      break;
    case DomainId::Clipboard:
      if (owner.clipboard && !owner.clipboard->ConfigureExposure()) return false;
      break;
    case DomainId::Credentials:
      if (owner.credentials && !owner.credentials->ConfigureExposure()) return false;
      break;
    default:
      break;
  }
  // Re-order Navigator.prototype if this domain adds a Navigator member.
  switch (id) {
    case DomainId::Gpu:
    case DomainId::Permissions:
    case DomainId::Geolocation:
    case DomainId::Clipboard:
    case DomainId::Credentials:
    case DomainId::Locks:
    case DomainId::WakeLock:
    case DomainId::Midi:
    case DomainId::Gamepad:
    case DomainId::ServiceWorker:
    case DomainId::Media:
      if (!owner.environment->OrderNavigator()) return false;
      break;
    default:
      break;
  }
  // Link interface inheritance & order newly materialized prototypes.
  // When called inside MaterializeAllLazy, the caller runs one bulk pass at the end.
  if (!bulkMaterializing) {
    size_t count = 0;
    const char* const* names = LazyDomainGlobals(id, &count);
    if (names && count > 0) {
      for (size_t i = 0; i < count; ++i) {
        if (!LinkAndOrderInterface(owner.cx, global, names[i])) return false;
      }
      if (id == DomainId::Animation) {
        if (!LinkAndOrderInterface(owner.cx, global, "Document") ||
            !LinkAndOrderInterface(owner.cx, global, "Element")) {
          return false;
        }
      }
    } else {
      if (!LinkInterfaceObjects(owner.cx, global) || !OrderInterfacePrototypes(owner.cx, global))
        return false;
    }
  }
  return true;
}

}  // namespace

bool BrowsingContext::EnsureDomain(DomainId id) {
  if (DomainInstalled(id)) return true;
  const auto& caps = CurrentCapabilities();
  if (!caps.Enabled(id)) return true;
  // Mark installed up-front to prevent re-entrant recursion during Install().
  // Also suppress PageEnumerate -> MaterializeAllLazy while a single domain's
  // Install() inspects page own keys (e.g. web_gpu/install.cpp secure registration).
  materializedDomains |= (1u << unsigned(id));
  MarkDomainMaterialized(id);
  const bool bulkMaterializing = lazyEnumerateGuard;
  struct EnumerateGuard {
    bool& flag;
    bool prev;
    explicit EnumerateGuard(bool& f) : flag(f), prev(f) { flag = true; }
    ~EnumerateGuard() { flag = prev; }
  } enumGuard(lazyEnumerateGuard);
  BrowsingContext* origin = parent ? parent : predecessor;
  JSAutoRealm realm(cx, page);
  if (postFinish && !ClearLazyPrototypeHooksFor(*this, id)) return false;

  switch (id) {
    case DomainId::Security: {
      security = std::make_unique<web_security::Realm>(cx, page, *interaction, *environment, *document);
      if (!security->Install()) return false;
      if (parent && parent->security) security->InheritFrom(*parent->security);
      if (trusted) trusted->SetSecurity(security.get());
      if (scheduling) {
        security->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::Audio: {
      audio = std::make_unique<web_audio::Realm>(cx, page, *helpers, *interaction);
      if (!audio->Install()) return false;
      environment->SetOwnerPort("audio", &web_audio::ConfigureProfileGroup, cx);
      if (messaging) BindMessagingCrossPorts(*this);
      if (scheduling) {
        audio->SetClockPort([](void* context) {
          return static_cast<execution_scheduling::Realm*>(context)->ClockSeconds();
        }, scheduling);
        audio->SetTaskPort([](void* context, JS::HandleObject callback) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(callback);
        }, scheduling);
      }
      break;
    }
    case DomainId::Workers: {
      workers = std::make_unique<web_workers::Realm>(cx, page, *helpers, *interaction,
                                                     origin ? origin->workers.get() : nullptr);
      if (!workers || !workers->Install(true)) return false;
      BindObjectUrlWorkers(*this);
      workers->SetObjectUrlPort([](void* context, const std::string& url,
                                   std::string* bytes, std::string* type) {
        return static_cast<web_platform::Realm*>(context)->ReadObjectUrl(url, bytes, type);
      }, platform.get());
      workers->SetEnvironmentPort([](void* context, std::string* result) {
        return static_cast<browser_environment::Environment*>(context)->ExportWorkerProfile(result);
      }, environment.get());
      BindWorkerScriptUrls(*this);
      if (messaging) BindMessagingCrossPorts(*this);
      if (broadcast && !broadcastRoute) {
        broadcastRoute = std::make_unique<BroadcastRoute>(cx, page, *broadcast, workers.get(), nullptr);
        BindBroadcastRoute(*broadcastRoute);
      }
      if (serviceWorker) {
        serviceWorker->SetClient(workers.get(), parent != nullptr, [](void* context) {
          return static_cast<document_model::Realm*>(context)->DocumentParsed();
        }, document.get());
      }
      if (scheduling) BindWorkerTasks(*workers, *scheduling);
      break;
    }
    case DomainId::Crypto: {
      if (!web_crypto::Install(cx, page, *helpers)) return false;
      break;
    }
    case DomainId::TrustedTypes: {
      trusted = std::make_unique<web_trusted_types::Realm>(cx, page, *helpers);
      if (!trusted->Install()) return false;
      if (security) trusted->SetSecurity(security.get());
      break;
    }
    case DomainId::Geometry: {
      geometry = std::make_unique<web_geometry::Realm>(cx, page, *helpers);
      if (!geometry->Install()) return false;
      JS::RootedObject rangePrototype(cx, document->rangePrototype());
      if (!rangePrototype || !geometry->InstallRangeProjection(rangePrototype,
          [](void* context, JS::HandleValue value, JS::MutableHandleObjectVector elements) {
            return static_cast<document_model::Realm*>(context)->RangeContents(value, elements);
          }, document.get())) return false;
      JS::RootedObject elementPrototype(cx, document->elementPrototype());
      if (!elementPrototype || !geometry->InstallElementProjection(elementPrototype,
          [](void* context, JS::HandleValue value) {
            return static_cast<document_model::Realm*>(context)->CheckElementReceiver(value);
          }, document.get())) return false;
      geometry->SetExceptionPort([](void* context, const char* name, const char* message) {
        return static_cast<document_model::Realm*>(context)->ThrowException(name, message);
      }, document.get());
      environment->SetOwnerPort("fonts", &web_geometry::ConfigureProfileGroup, cx);
      if (styling && !BindGeometryPorts(*this)) return false;
      break;
    }
    case DomainId::FontLoading: {
      JS::RootedObject content(cx, document->document());
      if (!content) return false;
      if (!font_loading::Install(cx, page, *helpers, *interaction, content, &document_model::IsDocumentValue))
        return false;
      break;
    }
    case DomainId::Canvas: {
      JS::RootedObject canvasPrototype(cx, document->canvasPrototype());
      if (!canvasPrototype) return false;
      canvas = std::make_unique<web_canvas::Realm>(cx, page, *helpers, canvasPrototype, *interaction);
      canvas->SetElementCheck(&CanvasElementCheck, document.get());
      if (geometry) {
        canvas->SetMatrixFactory([](void* context, const double* components, JS::MutableHandleObject result) {
          return static_cast<web_geometry::Realm*>(context)->MatrixFrom2D(components, result);
        }, geometry.get());
      }
      if (!canvas->Install()) return false;
      document->SetCanvasDimensionPort([](void* context, JS::HandleObject element,
                                          JS::HandleValue width, JS::HandleValue height) {
        return static_cast<web_canvas::Realm*>(context)->DimensionsChanged(element, width, height);
      }, canvas.get());
      environment->SetOwnerPort("canvas", &web_canvas::ConfigureFingerprintGroup, cx);
      if (graphics) {
        canvas->SetContextPort(&web_graphics::ContextPort, graphics->state());
      } else if (caps.Lazy(DomainId::Graphics)) {
        canvas->SetContextPort(&LazyWebGLContextPort, this);
      }
      BindStylingToCanvas(*this);
      BindMediaCrossPorts(*this);
      break;
    }
    case DomainId::Graphics: {
      graphics = std::make_unique<web_graphics::Realm>(cx, page, *helpers, *environment);
      if (!graphics->Install()) return false;
      web_graphics::SetReadPixelsFilter(&web_canvas::PerturbExportedPixels);
      if (canvas) canvas->SetContextPort(&web_graphics::ContextPort, graphics->state());
      break;
    }
    case DomainId::Styling: {
      JS::RootedObject content(cx, document->document());
      JS::RootedObject shadowPrototype(cx, document->shadowPrototype());
      if (!content || !shadowPrototype) return false;
      styling = std::make_unique<web_styling::Realm>(cx, page, *helpers, *environment, content, shadowPrototype);
      styling->SetRangeBrandPort(&document_model::IsAbstractRangeValue);
      styling->SetEventTargetPort([](void* context, JS::HandleObject target) {
        return static_cast<interaction::Realm*>(context)->Attach(target);
      }, interaction.get());
      if (!styling->Install()) return false;
      BindStylingToCanvas(*this);
      environment->SetOwnerPort("mediaFeatures", &web_styling::ConfigureProfileGroup, cx);
      styling->SetDocumentPorts(&StyleChain, &StyleSheets, document.get(), &StyleRelation);
      styling->SetDocumentNodePort([](void* context, uint64_t doc, uint64_t key,
                                     JS::MutableHandleValue result) {
        return static_cast<document_model::Realm*>(context)->ReadStyleNode(doc, key, result);
      }, document.get());
      styling->SetDocumentSourcePorts([](void* context, uint64_t doc, uint64_t key,
                                          std::vector<document_model::StyleSheetSource>* result) {
        return static_cast<document_model::Realm*>(context)->ReadStyleScope(doc, key, result);
      }, [](void* context, JS::HandleObject node, JS::HandleValue expected, JS::HandleValue value) {
        return static_cast<document_model::Realm*>(context)->AssociateStyleSheet(node, expected, value);
      }, document.get());
      document->SetStyleElementPort([](void* context, uint64_t doc, uint64_t key,
                                       document_model::StyleElementAction action, bool disabled,
                                       JS::MutableHandleValue result) {
        return static_cast<web_styling::Realm*>(context)->StyleElement(doc, key, action, disabled, result);
      }, styling.get());
      styling->SetDocumentListPorts([](void* context, JS::HandleValue receiver, JS::MutableHandleValue result, bool shadow) {
        return static_cast<document_model::Realm*>(context)->ResolveStyleSheets(receiver, result, shadow);
      }, [](void* context, JS::HandleObject doc, document_model::StyleSheetScope* scope,
              std::vector<document_model::StyleSheetSource>* result) {
        return static_cast<document_model::Realm*>(context)->ReadDocumentStyleSources(doc, scope, result);
      }, document.get());
      document->SetStyleDocumentListPort([](void* context, JS::HandleObject doc, JS::MutableHandleValue result) {
        return static_cast<web_styling::Realm*>(context)->NewDocumentList(doc, result);
      }, styling.get());
      styling->SetExceptionPort([](void* context, const char* name, const char* message) {
        return static_cast<document_model::Realm*>(context)->ThrowException(name, message);
      }, document.get());
      document->SetStyleDeclarationPort(styling->DeclarationPort());
      BindAdoptedStyles(*this);
      BindStyleNotifications(*this);
      if (geometry && !BindGeometryPorts(*this)) return false;
      if (scheduling) BindStylingTasks(*styling, *scheduling);
      if (navigatorNetwork) BindStylingLoads(*this, *navigatorNetwork);
      break;
    }
    case DomainId::Rtc: {
      rtc = std::make_unique<web_rtc::Realm>(cx, page, *helpers, *interaction);
      rtc->SetWorkerCheck(&web_workers::Realm::IsWorker);
      web_rtc::Realm::ExceptionPorts rtcExceptions;
      rtcExceptions.create = &document_model::CreateDerivedException;
      rtcExceptions.data = &document_model::DerivedExceptionData;
      rtc->SetExceptionPorts(rtcExceptions);
      if (!rtc->Install()) return false;
      environment->SetOwnerPort("rtc", &web_rtc::ConfigureProfileGroup, cx);
      BindMediaCrossPorts(*this);
      if (scheduling) {
        rtc->SetTaskPort([](void* context, JS::HandleObject task, double delay_ms) {
          return static_cast<execution_scheduling::Realm*>(context)->PostDelayedTask(task, delay_ms);
        }, scheduling);
      }
      break;
    }
    case DomainId::Media: {
      media = std::make_unique<web_media::Realm>(cx, page, *helpers, *interaction, *environment);
      if (geometry) {
        JS::RootedObject prototype(cx, geometry->ReadOnlyRectPrototype());
        media->SetImageRectPrototype(prototype);
      }
      if (!media->Install()) return false;
      media->SetAutoplayBrandPorts(document_model::IsMediaElementValue, web_audio::IsAudioContextValue);
      BindMediaCrossPorts(*this);
      environment->SetMediaPort([](void* context, JS::HandleObject group) {
        return static_cast<web_media::Realm*>(context)->Configure(group);
      }, media.get());
      environment->SetMediaDescribe([](void* context, JS::MutableHandleValue result) {
        return static_cast<web_media::Realm*>(context)->Describe(result);
      }, media.get());
      document->SetMediaKeysCheckPort([](void*, JS::HandleValue value) {
        return web_media::IsMediaKeysValue(value);
      }, nullptr);
      document->SetTextTrackPorts({web_media::NewElementTextTrackList,
                                   web_media::AppendElementTextTrack});
      document->SetTimeRangesPort({web_media::NewEmptyTimeRanges});
      break;
    }
    case DomainId::IndexedDB: {
      indexeddb = std::make_unique<web_indexeddb::Realm>(cx, page, *helpers, *interaction,
          *environment, origin ? origin->indexeddb.get() : nullptr);
      if (!indexeddb->Install()) return false;
      if (scheduling) {
        indexeddb->SetTaskPort([](void* context, JS::HandleObject callback) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(callback);
        }, scheduling);
      }
      break;
    }
    case DomainId::Gpu: {
      gpu = std::make_unique<web_gpu::Realm>(cx, page, *helpers, *interaction, *environment);
      if (!gpu->Install()) return false;
      break;
    }
    case DomainId::Permissions: {
      permissions = std::make_unique<web_permissions::Realm>(cx, page, *helpers, *interaction,
          origin ? origin->permissions.get() : nullptr);
      JS::RootedObject navigatorPrototype(cx, environment->navigatorPrototype());
      if (!permissions->Install(navigatorPrototype)) return false;
      environment->SetPermissionsPort([](void* context, JS::HandleObject group) {
        return static_cast<web_permissions::Realm*>(context)->Configure(group);
      }, permissions.get());
      environment->SetPermissionsDescribe([](void* context, JS::MutableHandleValue result) {
        return static_cast<web_permissions::Realm*>(context)->Describe(result);
      }, permissions.get());
      if (scheduling) {
        permissions->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::Geolocation: {
      if (caps.Enabled(DomainId::Permissions) && !EnsureDomain(DomainId::Permissions)) return false;
      geolocation = std::make_unique<web_geolocation::Realm>(cx, page, *helpers,
          origin ? origin->geolocation.get() : nullptr);
      if (permissions) {
        geolocation->SetPermissionPort([](void* context) {
          return static_cast<web_permissions::Realm*>(context)->StateOf("geolocation");
        }, permissions.get());
      }
      JS::RootedObject navigatorPrototype(cx, environment->navigatorPrototype());
      if (!geolocation->Install(navigatorPrototype)) return false;
      environment->SetGeolocationPort([](void* context, JS::HandleObject group) {
        return static_cast<web_geolocation::Realm*>(context)->Configure(group);
      }, geolocation.get());
      if (scheduling) {
        geolocation->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::Speech: {
      speech = std::make_unique<web_speech::Realm>(cx, page, *helpers, *interaction,
          origin ? origin->speech.get() : nullptr);
      if (!speech->Install()) return false;
      environment->SetSpeechPort([](void* context, JS::HandleObject group) {
        return static_cast<web_speech::Realm*>(context)->Configure(group);
      }, speech.get());
      if (scheduling) {
        speech->SetTaskPort([](void* context, JS::HandleObject task, double delay_ms) {
          return static_cast<execution_scheduling::Realm*>(context)->PostDelayedTask(task, delay_ms);
        }, scheduling);
      }
      break;
    }
    case DomainId::Broadcast: {
      broadcast = std::make_unique<web_broadcast::Realm>(cx, page, *helpers, *interaction,
          *environment, origin ? origin->broadcast.get() : nullptr);
      if (!broadcast->Install()) return false;
      broadcastRoute = std::make_unique<BroadcastRoute>(cx, page, *broadcast, workers.get(), nullptr);
      BindBroadcastRoute(*broadcastRoute);
      if (scheduling) {
        broadcast->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::Messaging: {
      messaging = std::make_unique<web_messaging::Realm>(cx, page, *helpers, *interaction);
      if (!messaging->Install()) return false;
      environment->SetClonePort([](void* context, JS::HandleValue value, JS::HandleValue transfer,
          JS::HandleObject destination, JS::MutableHandleValue result, JS::MutableHandleObject ports) {
        return static_cast<web_messaging::Realm*>(context)->Clone(value, transfer, destination, result, ports);
      }, messaging.get());
      BindMessagingCrossPorts(*this);
      web_workers::SetPortTransfer(&web_messaging::Realm::IsPort, &web_messaging::Realm::BridgePort, 0x40000000u);
      if (scheduling) {
        messaging->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::Clipboard: {
      clipboard = std::make_unique<web_clipboard::Realm>(cx, page, *helpers);
      clipboard->SetBlobBrandPort(web_platform::IsBlobValue);
      if (!clipboard->Install()) return false;
      JS::RootedObject eventTarget(cx, interaction->prototype()), navigatorPrototype(cx, environment->navigatorPrototype());
      if (!clipboard->InstallNavigatorClipboard(eventTarget, navigatorPrototype,
          [](void* context, JS::HandleObject target) {
            return static_cast<interaction::Realm*>(context)->Attach(target);
          }, interaction.get())) return false;
      break;
    }
    case DomainId::Credentials: {
      credentials = std::make_unique<web_credentials::Realm>(cx, page, *helpers);
      if (!credentials->Install()) return false;
      JS::RootedObject navigatorPrototype(cx, environment->navigatorPrototype());
      if (!credentials->InstallNavigator(navigatorPrototype)) return false;
      break;
    }
    case DomainId::Locks: {
      locks = std::make_unique<web_locks::Realm>(cx, page, *helpers, *environment,
                                                 origin ? origin->locks.get() : nullptr);
      if (!locks->Install()) return false;
      if (scheduling) {
        locks->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::WakeLock: {
      wakeLock = std::make_unique<web_wake_lock::Realm>(cx, page, *helpers, *interaction, *environment);
      if (!wakeLock->Install()) return false;
      if (scheduling) {
        wakeLock->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::Midi: {
      midi = std::make_unique<web_midi::Realm>(cx, page, *helpers, *interaction, *environment);
      if (!midi->Install()) return false;
      break;
    }
    case DomainId::Gamepad: {
      gamepad = std::make_unique<web_gamepad::Realm>(cx, page, *helpers);
      if (!gamepad->Install()) return false;
      break;
    }
    case DomainId::Animation: {
      animation = std::make_unique<web_animation::Realm>(cx, page, *helpers, *interaction);
      web_animation::Realm::DocumentPorts ports;
      ports.kind = [](void* c, JS::HandleValue v) {
        return static_cast<document_model::Realm*>(c)->AnimationNodeKind(v);
      };
      ports.document = [](void* c, JS::HandleObject node, JS::MutableHandleObject out) {
        return static_cast<document_model::Realm*>(c)->AnimationNodeDocument(node, out);
      };
      ports.inScope = [](void* c, JS::HandleObject root, JS::HandleObject node, bool subtree, bool* result) {
        return static_cast<document_model::Realm*>(c)->AnimationInScope(root, node, subtree, result);
      };
      ports.mainDocument = [](void* c) { return static_cast<document_model::Realm*>(c)->document(); };
      ports.context = document.get();
      animation->SetDocumentPorts(ports);
      JS::RootedObject animationDocument(cx, document->animationDocumentPrototype());
      JS::RootedObject animationElement(cx, document->elementPrototype());
      if (!animation->Install(animationDocument, animationElement)) return false;
      if (scheduling) {
        web_animation::Realm::SchedulingPorts sports;
        sports.now = [](void* context, JS::HandleObject p) {
          return static_cast<execution_scheduling::Realm*>(context)->DocumentNow(p);
        };
        sports.post = [](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        };
        sports.postDelayed = [](void* context, JS::HandleObject task, double ms) {
          return static_cast<execution_scheduling::Realm*>(context)->PostDelayedTask(task, ms);
        };
        sports.context = scheduling;
        animation->SetSchedulingPorts(sports);
      }
      break;
    }
    case DomainId::ServiceWorker: {
      serviceWorker = std::make_unique<web_service_worker::Realm>(cx, page, *helpers, *interaction, *environment,
          origin ? origin->serviceWorker.get() : nullptr);
      if (!serviceWorker->Install()) return false;
      if (workers) {
        serviceWorker->SetClient(workers.get(), parent != nullptr, [](void* context) {
          return static_cast<document_model::Realm*>(context)->DocumentParsed();
        }, document.get());
      }
      if (scheduling) {
        serviceWorker->SetTaskPort([](void* context, JS::HandleObject task) {
          return static_cast<execution_scheduling::Realm*>(context)->PostTask(task);
        }, scheduling);
      }
      break;
    }
    case DomainId::Observers: {
      observers = std::make_unique<web_observers::Realm>(cx, page, *helpers, *document);
      if (!observers->Install()) return false;
      observers->SetGeometryPorts(
          [](void* raw, JS::HandleObject element, web_observers::Realm::GeometryBox* out) {
            auto& self = *static_cast<BrowsingContext*>(raw);
            *out = {};
            if (!self.geometry) return true;
            std::array<double, 4> border{}, content{};
            bool present = false, cPresent = false, uPresent = false;
            if (!self.geometry->MeasureElement(element, &border, &present, false)) return false;
            out->present = present;
            if (!present) return true;
            if (!self.geometry->MeasureElement(element, &content, &cPresent, true)) return false;
            web_geometry::Realm::UsedBox used;
            if (!self.geometry->MeasureUsed(element, &used, &uPresent)) return false;
            for (int i = 0; i < 4; ++i) {
              out->border[i] = border[i];
              out->content[i] = cPresent ? content[i] : border[i];
              out->padding[i] = uPresent ? used.padding[i] : 0.0;
            }
            JS::RootedValue dprVal(self.cx);
            if (JS_GetProperty(self.cx, self.page, "devicePixelRatio", &dprVal) && dprVal.isNumber() &&
                dprVal.toNumber() > 0) {
              out->dpr = dprVal.toNumber();
            }
            return true;
          },
          [](void* raw, double x, double y, double width, double height, JS::MutableHandleObject out) {
            auto& self = *static_cast<BrowsingContext*>(raw);
            if (!self.geometry) { out.set(nullptr); return true; }
            return self.geometry->NewReadOnlyRect(x, y, width, height, out);
          },
          this);
      if (scheduling) {
        observers->SetMicrotaskPort([](void* context, JS::HandleObject callback) {
          return static_cast<execution_scheduling::Realm*>(context)->QueueMicrotask(callback);
        }, scheduling);
        observers->SetClockPort([](void* context) {
          return static_cast<execution_scheduling::Realm*>(context)->ClockSeconds() * 1000.0;
        }, scheduling);
      }
      break;
    }
    case DomainId::Count:
      return true;
  }

  if (postFinish) {
    if (!PostMaterializeFixup(*this, id, bulkMaterializing)) return false;
  }
  return true;
}

bool BrowsingContext::MaterializeAllLazy() {
  if (lazyEnumerateGuard) return true;
  const auto& caps = CurrentCapabilities();
  if (!caps.AnyLazy()) return true;
  lazyEnumerateGuard = true;
  bool anyInstalled = false;
  static constexpr DomainId kCanonicalOrder[] = {
      DomainId::Security, DomainId::Audio, DomainId::Workers, DomainId::Crypto,
      DomainId::TrustedTypes, DomainId::Geometry, DomainId::FontLoading,
      DomainId::Canvas, DomainId::Graphics, DomainId::Styling, DomainId::Rtc,
      DomainId::Media, DomainId::IndexedDB, DomainId::Gpu, DomainId::Permissions,
      DomainId::Geolocation, DomainId::Speech, DomainId::Broadcast,
      DomainId::Messaging, DomainId::Clipboard, DomainId::Credentials,
      DomainId::Locks, DomainId::WakeLock, DomainId::Midi, DomainId::Gamepad,
      DomainId::Animation, DomainId::ServiceWorker, DomainId::Observers,
  };
  bool ok = true;
  for (DomainId id : kCanonicalOrder) {
    if (caps.Lazy(id) && !DomainInstalled(id)) {
      anyInstalled = true;
      if (!EnsureDomain(id)) { ok = false; break; }
    }
  }
  if (ok && anyInstalled && postFinish) {
    JS::RootedObject global(cx, page);
    ok = LinkInterfaceObjects(cx, global) && OrderInterfacePrototypes(cx, global);
  }
  lazyEnumerateGuard = false;
  return ok;
}

}  // namespace ruyijs
