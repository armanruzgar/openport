#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <type_traits>

#include "openport/server/api.hpp"
#include "openport/server/web_policy.hpp"

namespace openport::server {

using AsyncApiHandler = std::function<void(const ApiRequest&, ApiCompletion)>;
using ApiHandler = std::function<ApiResponse(const ApiRequest&)>;

/// Fails as WebServer::start would on a port it cannot bind now (one another server
/// holds, say), so it can be found before anything else starts: std::runtime_error
/// naming the address and the port. An address that is not an IP address is left to
/// WebServer::start, which refuses it naming --address. Binds nothing that outlives
/// the call.
void check_port(const std::string& address, unsigned short port);

/// HTTP and WebSocket server for the web terminal.
///
/// - `/api/...` goes to the API handler.
/// - `/ws` upgrades to a WebSocket that receives every `broadcast()` message.
///   A client that falls behind gets the latest message rather than a backlog.
/// - Anything else is a file under `web_root`; unknown paths without an extension
///   fall back to index.html so the single-page app can route them.
class WebServer {
 public:
  /// `allowed_hosts` names the server may be addressed by besides IP addresses,
  /// localhost and the allowed origins' hosts (see host_allowed).
  /// `read_timeout` bounds each HTTP request body and keep-alive idle time; a request
  /// header is due sooner (kHttpHeaderTimeout).
  /// API completion waits have no deadline; a response write gets 60 seconds for each
  /// piece the client takes, however long the whole response takes.
  WebServer(std::string address, unsigned short port, std::filesystem::path web_root,
            AsyncApiHandler api, std::vector<std::string> allowed_origins = {}, std::string write_token = {},
            std::vector<std::string> allowed_hosts = {}, std::vector<NamedToken> tokens = {}, bool require_token = false,
            std::shared_ptr<Sandboxes> sandboxes = {}, std::string client_ip_header = {}, std::shared_ptr<TokenFile> token_file = {},
            std::chrono::steady_clock::duration read_timeout = std::chrono::seconds(60));
  template <class Handler> requires std::is_invocable_r_v<ApiResponse, Handler, const ApiRequest&>
  WebServer(std::string address, unsigned short port, std::filesystem::path web_root,
            Handler api, std::vector<std::string> allowed_origins = {}, std::string write_token = {},
            std::vector<std::string> allowed_hosts = {}, std::vector<NamedToken> tokens = {}, bool require_token = false,
            std::shared_ptr<Sandboxes> sandboxes = {}, std::string client_ip_header = {}, std::shared_ptr<TokenFile> token_file = {},
            std::chrono::steady_clock::duration read_timeout = std::chrono::seconds(60))
      : WebServer(std::move(address), port, std::move(web_root),
                  AsyncApiHandler([api = std::move(api)](const ApiRequest& request, ApiCompletion complete) {
                    complete(api(request));
                  }), std::move(allowed_origins), std::move(write_token), std::move(allowed_hosts), std::move(tokens), require_token, std::move(sandboxes), std::move(client_ip_header), std::move(token_file), read_timeout) {}

  ~WebServer();
  WebServer(const WebServer&) = delete;
  WebServer& operator=(const WebServer&) = delete;

  /// Binds once per instance. A second start throws, even after stop or failure.
  /// Throws std::invalid_argument for an address that is not an IP address, and
  /// std::runtime_error naming the address and port if it cannot bind them.
  void start(int threads = 1);
  void stop();

  /// Sends `message` to every connected WebSocket client. Thread-safe.
  void broadcast(std::string message);

  /// Attach the local event publisher before start; /ws/events is opt-in and account-scoped.
  void set_event_stream(std::shared_ptr<Notifications> events);

  /// Replace the default memory-only signal secret store before start.
  void set_signal_secrets(std::shared_ptr<SignalSecrets> secrets);
  /// Directories the server keeps files in, cut from every path in API answers and live
  /// updates for callers who may not see them (ApiAccess::server_paths): a stored error
  /// that names a file then names it alone. Set before start.
  void set_private_directories(const std::vector<std::filesystem::path>& directories);
  /// Caps open HTTP connections (kHttpSessionMax by default); set before start.
  void set_http_session_limit(std::size_t limit);
  /// The time a connection has to send a request header (kHttpHeaderTimeout by default);
  /// set before start.
  void set_http_header_timeout(std::chrono::steady_clock::duration timeout);
  /// Caps open WebSocket sessions (kWebSocketSessionMax by default); set before start.
  void set_websocket_session_limit(std::size_t limit);

  /// The bound port (useful when constructed with port 0).
  [[nodiscard]] unsigned short port() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace openport::server
