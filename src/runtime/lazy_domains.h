#ifndef RUYIJS_LAZY_DOMAINS_H
#define RUYIJS_LAZY_DOMAINS_H

#include "runtime/capabilities.h"
#include "js/RootingAPI.h"
#include <cstddef>
#include <string_view>

namespace ruyijs {
struct BrowsingContext;

// Returns true and sets *out if |name| is a global property owned by a
// lazy-capable domain.
bool LookupLazyGlobalDomain(std::string_view name, DomainId* out);

// Returns the static list of global property names owned by |id| (used to
// link & order only the newly materialized interfaces of one domain).
const char* const* LazyDomainGlobals(DomainId id, size_t* count);

// Installs lightweight lazy stubs on Navigator.prototype, Document.prototype,
// and Element.prototype for any Lazy-configured domains so prototype key
// enumeration and property access work transparently before materialization.
bool InstallLazyPrototypeHooks(BrowsingContext& context);

// Updates [SecureContext] visibility of still-unmaterialized lazy stubs on
// Navigator.prototype whenever secure-context exposure changes.
bool SyncLazySecureHooks(BrowsingContext& context);

// Removes a domain's lazy prototype stubs immediately before its real
// Install() defines the real properties.
bool ClearLazyPrototypeHooksFor(BrowsingContext& context, DomainId id);

// Appends own property keys of still-unmaterialized Lazy domains directly to
// |properties| without materializing them (respecting enumerableOnly and
// [SecureContext] visibility).
bool AppendLazyEnumeratedGlobals(JSContext* cx, BrowsingContext& context,
                                 JS::HandleObject page,
                                 JS::MutableHandleIdVector properties,
                                 bool enumerableOnly);

// Returns true if |name| in lazy domain |id| is [SecureContext]-only.
bool IsLazyGlobalSecureOnly(DomainId id, std::string_view name);
}  // namespace ruyijs
#endif
