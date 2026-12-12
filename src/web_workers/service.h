#ifndef RUYIJS_WEB_WORKERS_SERVICE_H
#define RUYIJS_WEB_WORKERS_SERVICE_H
#include <memory>
#include <string>
#include <string_view>

namespace ruyijs::web_workers {
inline constexpr char kServiceRequest = '\x05', kServiceReply = '\x06';
struct ServiceReply {
  std::shared_ptr<void> target;
  void (*send)(void*, std::string&&) noexcept = nullptr;
  void (*fail)(void*) noexcept = nullptr;
};
// Runtime binds an existing owner's session. Transport never interprets its data.
struct Service {
  std::shared_ptr<void> owner;
  bool (*request)(void*, std::string_view, std::string*) = nullptr;
  bool (*requestAsync)(void*, std::string_view, ServiceReply, bool* deferred, std::string*) = nullptr;
};
using ServiceFactory = bool (*)(void*, Service*);
}
#endif
