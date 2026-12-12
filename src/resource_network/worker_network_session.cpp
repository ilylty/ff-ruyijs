// The parent side of a Worker's fetch/XHR/importScripts: one session per
// Worker, opened by the runtime's composed service factory, served from the
// Worker poll task. Network requests run asynchronously on this context's
// AsyncHttp transport (when bound) so the main JS event loop stays responsive
// while a Worker waits for HTTP I/O; Cookie, NetLog, redirects and Necko keep
// their single owner (worker_network_wire.h).
#include "resource_network/state.h"
#include "resource_network/async_http.h"
#include "resource_network/worker_network_wire.h"
#include "js/Realm.h"

namespace ruyijs::resource_network {
namespace wire = worker_network_wire;
namespace {
bool EncodeWorkerOutcome(bool ok, const HttpResult& result, std::string* reply) {
  if (wire::EncodeResult(ok, result, reply)) return true;
  HttpResult failure;
  failure.error = "Worker network response exceeds the channel limits";
  return wire::EncodeResult(false, failure, reply);
}
struct AsyncWorkerFlight {
  Realm::WorkerNetworkReply sink;
};
void FinishWorkerNetwork(void* target, AsyncHttpResult&& outcome) noexcept {
  auto& flight = *static_cast<AsyncWorkerFlight*>(target);
  if (!flight.sink.send) return;
  const bool ok = outcome.outcome == AsyncHttpOutcome::Http && outcome.ok;
  std::string encoded;
  if (EncodeWorkerOutcome(ok, outcome.response, &encoded)) {
    flight.sink.send(flight.sink.target.get(), std::move(encoded));
  } else if (flight.sink.fail) {
    flight.sink.fail(flight.sink.target.get());
  }
}
}  // namespace
bool Realm::WorkerNetworkRequest(std::string_view frame, std::string* reply) {
  if (!state_) return false;
  State& s = *state_;
  JSAutoRealm realm(s.cx, s.page);
  if (frame.size() == 1 && frame[0] == wire::kContext) {
    HttpContext context;
    if (!s.resources.ReadHttpContext(&context) || !wire::EncodeContext(context, reply))
      return Error(s.cx, "Worker network context is unavailable");
    return true;
  }
  wire::Request request;
  if (frame.empty() || frame[0] != wire::kRequest || !wire::DecodeRequest(frame.substr(1), &request))
    return Error(s.cx, "Invalid Worker network frame");
  HttpResult result;
  const bool ok = PerformHttp(s.resources, request.method, request.url, request.headers,
                              request.body, &result, request.redirect, request.options);
  if (!EncodeWorkerOutcome(ok, result, reply))
    return Error(s.cx, "Worker network response exceeds the channel limits");
  return true;
}
bool Realm::WorkerNetworkRequestAsync(std::string_view frame, WorkerNetworkReply sink,
                                      bool* deferred, std::string* syncReply) {
  *deferred = false;
  if (!state_) return false;
  State& s = *state_;
  JSAutoRealm realm(s.cx, s.page);
  if (frame.size() == 1 && frame[0] == wire::kContext) {
    HttpContext context;
    if (!s.resources.ReadHttpContext(&context) || !wire::EncodeContext(context, syncReply))
      return Error(s.cx, "Worker network context is unavailable");
    return true;
  }
  if (!s.asyncSource || !sink.send) return WorkerNetworkRequest(frame, syncReply);
  wire::Request request;
  if (frame.empty() || frame[0] != wire::kRequest || !wire::DecodeRequest(frame.substr(1), &request))
    return Error(s.cx, "Invalid Worker network frame");
  auto flight = std::make_shared<AsyncWorkerFlight>(AsyncWorkerFlight{std::move(sink)});
  AsyncHttpTicket ticket;
  const auto status = StartAsyncHttp(
      s.asyncSource,
      {request.method, request.url, request.headers, request.body, request.redirect, request.options},
      {flight, FinishWorkerNetwork}, &ticket);
  if (status.code != ErrorCode::None) {
    HttpResult failure;
    failure.error = (status.message && *status.message) ? status.message : "Worker async HTTP admission failed";
    if (!EncodeWorkerOutcome(false, failure, syncReply))
      return Error(s.cx, "Worker network response exceeds the channel limits");
    return true;
  }
  *deferred = true;
  return true;
}
}
