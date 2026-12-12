#include "runtime/secure_exposure.h"
#include "runtime/capabilities.h"
#include "runtime/lazy_domains.h"
#include "runtime/browsing_context.h"
#include "web_crypto/realm.h"
#include "web_geolocation/realm.h"
#include "web_geometry/system_font.h"
#include "domain/styling/css_font_value.h"

namespace ruyijs {
bool ConfigureSecureExposure(BrowsingContext& context) {
  const auto& caps = CurrentCapabilities();
  if (caps.Enabled(DomainId::Geometry) || caps.Enabled(DomainId::Styling)) {
    std::string osLocale;
    if (!context.environment->ReadOsLocale(&osLocale)) return false;
    web_geometry::SetBrowserLanguage(osLocale);
    double ratio = 1;
    if (!context.environment->ReadDevicePixelRatio(&ratio)) return false;
    web_geometry::SetDevicePixelRatio(ratio);
    domain::styling::CssSetInitialFontFamily(web_geometry::DefaultGenericFamily());
  }
  return (!caps.Eager(DomainId::Crypto) || web_crypto::ConfigureExposure(context.cx, context.page)) &&
         (!context.geolocation || web_geolocation::ConfigureExposure(context.cx, context.page)) &&
         (!context.locks || context.locks->ConfigureExposure()) &&
         (!context.media || context.media->ConfigureExposure()) &&
         (!context.gpu || context.gpu->ConfigureExposure()) &&
         (!context.wakeLock || context.wakeLock->ConfigureExposure()) &&
         (!context.midi || context.midi->ConfigureExposure()) &&
         (!context.serviceWorker || context.serviceWorker->ConfigureExposure()) &&
         (!context.clipboard || context.clipboard->ConfigureExposure()) &&
         (!context.credentials || context.credentials->ConfigureExposure()) &&
         (!context.navigatorNetwork || context.navigatorNetwork->ConfigureExposure()) &&
         context.interaction->ConfigureExposure() &&
         context.document->ConfigureExposure() &&
         context.environment->ConfigureSecureMembers() &&
         SyncLazySecureHooks(context) &&
         context.environment->OrderNavigator();
}
}  // namespace ruyijs
