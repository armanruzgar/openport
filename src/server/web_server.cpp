#include "openport/server/web_server.hpp"
#include "openport/server/sandboxes.hpp"

#include <boost/asio/dispatch.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <algorithm>
#include <cctype>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <array>
#include <atomic>
#include <sstream>
#include <set>
#include <future>
#include <fstream>
#include <cstdio>
#include <map>
#include <nlohmann/json.hpp>
#include <mutex>
#include <stdexcept>
#include <optional>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "openport/server/web_policy.hpp"

namespace openport::server {

StaticFile resolve_static_file(const std::filesystem::path& root, std::string_view target) {
  target = target.substr(0, target.find('?'));
  if (target.empty() || target.front() != '/') return {400, {}, "path must start with one slash"};
  target.remove_prefix(1);
  std::filesystem::path relative;
  while (!target.empty()) {
    const auto slash = target.find('/');
    const auto encoded = target.substr(0, slash);
    if (encoded.empty()) return {400, {}, "absolute or empty path component"};
    std::string component;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
      char c = encoded[i];
      if (c == '%') {
        if (i + 2 >= encoded.size()) return {400, {}, "malformed path escape"};
        unsigned int byte = 0;
        const auto [end, ec] =
            std::from_chars(encoded.data() + i + 1, encoded.data() + i + 3, byte, 16);
        if (ec != std::errc{} || end != encoded.data() + i + 3) {
          return {400, {}, "malformed path escape"};
        }
        c = static_cast<char>(byte);
        i += 2;
      }
      if (c == '/' || c == '\\' || c == '\0') return {400, {}, "forbidden path separator or NUL"};
      component += c;
    }
    const std::filesystem::path part(component);
    if (component == ".." || part.has_root_path()) return {400, {}, "forbidden path component"};
    relative /= part;
    if (slash == std::string_view::npos) break;
    target.remove_prefix(slash + 1);
  }

  std::error_code ec;
  const auto canonical_root = std::filesystem::canonical(root, ec);
  if (ec || !std::filesystem::is_directory(canonical_root, ec)) {
    return {404, {}, "web terminal not built: run `npm run build` in web/, or pass --web-root"};
  }
  auto resolve = [&](const std::filesystem::path& path) -> StaticFile {
    const auto file = std::filesystem::weakly_canonical(canonical_root / path, ec);
    if (ec) return {403, {}, "cannot resolve path safely"};
    auto component = file.begin();
    for (const auto& root_component : canonical_root) {
      if (component == file.end() || *component++ != root_component) {
        return {403, {}, "path escapes web root"};
      }
    }
    if (!std::filesystem::is_regular_file(file, ec)) return {404, {}, "not a regular file"};
    return {200, file, {}};
  };
  if (relative.empty()) relative = "index.html";
  StaticFile file = resolve(relative);
  if (file.status != 404 || relative.has_extension()) return file;
  // Only missing client-side routes get the shell; directories and special files do not.
  const bool exists = std::filesystem::exists(canonical_root / relative, ec);
  if (ec || exists) return file;
  return resolve("index.html");
}

std::optional<std::string> normalize_origin(std::string_view origin) {
  const auto scheme = origin.find("://");
  if (scheme == std::string_view::npos) return std::nullopt;
  const auto protocol = origin.substr(0, scheme);
  if (protocol != "http" && protocol != "https") return std::nullopt;
  const auto authority = origin.substr(scheme + 3);
  auto normalize = [protocol](std::string_view value) -> std::optional<std::string> {
    if (value.empty() || value.find_first_of("/@\\?#% \t\r\n") != std::string_view::npos ||
        value.find('\0') != std::string_view::npos)
      return std::nullopt;
    const auto colon = value.rfind(':');
    const bool has_port =
        colon != std::string_view::npos && (value.front() != '[' || colon > value.find(']'));
    unsigned int port = protocol == "https" ? 443 : 80;
    auto name = value;
    if (has_port) {
      name = value.substr(0, colon);
      const auto text = value.substr(colon + 1);
      const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), port);
      if (ec != std::errc{} || end != text.data() + text.size() || port == 0 || port > 65535) {
        return std::nullopt;
      }
    }
    if (name.empty()) return std::nullopt;
    if (name.front() == '[') {
      boost::system::error_code ec;
      if (name.back() != ']') return std::nullopt;
      boost::asio::ip::make_address_v6(std::string(name.substr(1, name.size() - 2)), ec);
      if (ec) return std::nullopt;
    } else {
      for (const unsigned char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '.'))
          return std::nullopt;
      }
    }
    std::string normalized(name);
    for (char& c : normalized)
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return normalized + ":" + std::to_string(port);
  };
  const auto source = normalize(authority);
  if (!source) return std::nullopt;
  return std::string(protocol) + "://" + *source;
}

namespace {
/// A Host value's name, lowercased, without its port; empty when malformed.
std::string host_name(std::string_view host) {
  const auto authority = normalize_origin("http://" + std::string(host));
  if (!authority) return {};
  const std::string_view hostport = std::string_view(*authority).substr(7);
  return std::string(hostport.substr(0, hostport.rfind(':')));
}
}  // namespace

bool host_allowed(std::string_view host, const std::vector<std::string>& allowed_origins,
                  const std::vector<std::string>& allowed_hosts) {
  const auto name = host_name(host);
  if (name.empty()) return false;
  // Rebinding needs a name: IP literals and localhost cannot be pointed elsewhere.
  if (name.front() == '[') return true;  // an IPv6 literal normalize_origin validated
  boost::system::error_code ec;
  boost::asio::ip::make_address_v4(name, ec);
  if (!ec || name == "localhost" || name.ends_with(".localhost")) return true;
  for (const auto& origin : allowed_origins) {
    const auto normalized = normalize_origin(origin);
    if (!normalized) continue;
    const auto authority = std::string_view(*normalized).substr(normalized->find("://") + 3);
    if (host_name(authority) == name) return true;
  }
  return std::any_of(allowed_hosts.begin(), allowed_hosts.end(),
                     [&](const std::string& allowed) { return host_name(allowed) == name; });
}

bool websocket_origin_allowed(std::optional<std::string_view> origin, std::string_view host,
                              const std::vector<std::string>& allowed_origins) {
  if (!origin) return true;
  const auto source = normalize_origin(*origin);
  if (!source) return false;
  const auto scheme = source->substr(0, source->find("://") + 3);
  const auto destination = normalize_origin(scheme + std::string(host));
  if (source == destination) return true;
  for (const auto& allowed : allowed_origins) {
    if (source == normalize_origin(allowed)) return true;
  }
  return false;
}

std::vector<NamedToken> parse_token_file(std::string_view text, bool allow_empty) {
  std::vector<NamedToken> tokens;
  std::set<std::string> names, secrets;
  std::istringstream input{std::string(text)};
  std::string line;
  std::size_t number = 0;
  const auto identifier = [](std::string_view value) {
    return !value.empty() && value.size() <= 64 && std::all_of(value.begin(), value.end(), [](unsigned char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
  };
  const auto account_id = [](std::string_view value) {
    return !value.empty() && value.size() <= 40 && value.front() != '-' && value.back() != '-' &&
        value.find("--") == std::string_view::npos && std::all_of(value.begin(), value.end(), [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        });
  };
  while (std::getline(input, line)) {
    ++number;
    // A comment starts a field: '#' inside a secret is part of it.
    for (std::size_t hash = line.find('#'); hash != std::string::npos; hash = line.find('#', hash + 1))
      if (hash == 0 || std::isspace(static_cast<unsigned char>(line[hash - 1]))) { line.resize(hash); break; }
    std::istringstream fields(line);
    NamedToken token;
    std::string scopes, extra;
    if (!(fields >> token.name)) continue;
    const auto invalid = [&] { throw std::invalid_argument("Invalid token file at line " + std::to_string(number)); };
    if (!(fields >> scopes >> token.secret) || fields >> extra || !identifier(token.name) ||
        token.name == "system" || token.name == "loopback" || token.name == "unknown" || token.name == "legacy" ||
        !names.insert(token.name).second || !secrets.insert(token.secret).second) invalid();
    // At least 8 characters: a shorter secret could be guessed through the API.
    if (token.secret.size() < kTokenSecretMin ||
        !std::all_of(token.secret.begin(), token.secret.end(), [](unsigned char c) { return c > 32 && c < 127; })) invalid();
    std::set<std::string> seen;
    std::size_t offset = 0;
    do {
      const auto comma = scopes.find(',', offset);
      auto scope = scopes.substr(offset, comma == std::string::npos ? comma : comma - offset);
      if ((scope != "read" && scope != "replay" && scope != "admin" && scope != "trade:*" &&
           !(scope.starts_with("trade:") && account_id(std::string_view(scope).substr(6)))) ||
          !seen.insert(scope).second) invalid();
      token.scopes.push_back(std::move(scope));
      if (comma == std::string::npos) break;
      offset = comma + 1;
    } while (true);
    tokens.push_back(std::move(token));
  }
  if (tokens.empty() && !allow_empty) throw std::invalid_argument("Token file contains no tokens");
  return tokens;
}

TokenFile::TokenFile(std::filesystem::path path, std::string legacy_token)
    : path_(std::move(path)), legacy_token_(std::move(legacy_token)) {
  refresh(true);
  if (!snapshot_) throw std::invalid_argument(error_);
}
TokenFile::Stamp TokenFile::stamp() const {
  struct stat info {};
  if (::lstat(path_.c_str(), &info) != 0) throw std::invalid_argument("Cannot stat token file");
  const auto nanoseconds = [](const timespec& time) { return std::int64_t{time.tv_sec} * 1'000'000'000 + time.tv_nsec; };
#ifdef __APPLE__
  const auto written = nanoseconds(info.st_mtimespec), changed = nanoseconds(info.st_ctimespec);
#else
  const auto written = nanoseconds(info.st_mtim), changed = nanoseconds(info.st_ctim);
#endif
  return {static_cast<std::uint64_t>(info.st_ino), static_cast<std::uint64_t>(info.st_size), static_cast<std::uint64_t>(info.st_mode), written, changed};
}
void TokenFile::refresh(bool force) {
  try {
    const auto found = stamp();
    // Every request comes here: an unchanged file is not read again, and one that failed
    // (perhaps for a passing reason, such as no free descriptor) only every few seconds.
    const auto now = std::chrono::steady_clock::now();
    if (!force && stamp_ == found && (error_.empty() || now < retry_)) return;
    stamp_ = found;
    retry_ = now + std::chrono::seconds(5);
    // Named tokens carry admin and trade scopes: as with --notify-config, only a regular
    // file that no one but its owner, the user openportd runs as, can read or write.
    const int fd = ::open(path_.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 && errno != ELOOP) throw std::invalid_argument("Cannot read token file");
    struct Close { int fd; ~Close() { if (fd >= 0) ::close(fd); } } close{fd};
    struct stat info {};
    if (fd < 0 || ::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != ::geteuid() || (info.st_mode & 077) != 0)
      throw std::invalid_argument("Token file must be an owner-only regular file (chmod 600)");
    std::string text;
    char buffer[4096];
    for (;;) {
      const auto count = ::read(fd, buffer, sizeof buffer);
      if (count < 0) throw std::invalid_argument("Cannot read token file");
      if (count == 0) break;
      text.append(buffer, static_cast<std::size_t>(count));
    }
    auto tokens = parse_token_file(text, bool(snapshot_));
    for (const auto& token : tokens)
      if (token.secret == legacy_token_) throw std::invalid_argument("Named and legacy tokens must have different secrets");
    if (stamp() != found) throw std::invalid_argument("Token file changed while reading; retry reload");
    snapshot_ = std::make_shared<const Snapshot>(Snapshot{std::move(tokens), md::format_timestamp(md::now())});
    error_.clear();
  } catch (const std::invalid_argument& error) {
    if (error_ != error.what()) std::fprintf(stderr, "openportd: token reload: %s\n", error.what());
    error_ = error.what();
  }
}
std::shared_ptr<const TokenFile::Snapshot> TokenFile::snapshot() {
  const std::lock_guard lock(mutex_);
  refresh(false);
  return snapshot_;
}
ApiResponse TokenFile::reload() {
  const std::lock_guard lock(mutex_);
  refresh(true);
  if (!error_.empty()) return api_error(400, "TOKEN_FILE_INVALID", error_);
  auto names = nlohmann::json::array();
  for (const auto& token : snapshot_->tokens) names.push_back(token.name);
  return {200, nlohmann::json{{"names", names}, {"count", names.size()}, {"loaded_at", snapshot_->loaded_at}}.dump()};
}
bool TokenFile::valid(const NamedToken& token) {
  const auto current = snapshot();
  return std::any_of(current->tokens.begin(), current->tokens.end(), [&](const auto& found) {
    return found.name == token.name && found.secret == token.secret && found.scopes == token.scopes;
  });
}

std::optional<std::string> websocket_authorization(std::string_view bearer, std::string_view protocols) {
  if (protocols.empty()) return std::string(bearer);
  constexpr std::string_view prefix = "openport, openport.token.";
  if (!bearer.empty() || !protocols.starts_with(prefix)) return {};
  protocols.remove_prefix(prefix.size());
  if (protocols.empty() || protocols.size() % 2 != 0) return {};
  std::string secret;
  for (std::size_t offset = 0; offset < protocols.size(); offset += 2) {
    unsigned int byte = 0;
    const auto* begin = protocols.data() + offset;
    const auto [end, error] = std::from_chars(begin, begin + 2, byte, 16);
    // A legacy token may hold spaces or UTF-8, as its Bearer header can; not control bytes.
    if (error != std::errc{} || end != begin + 2 || byte < 32 || byte == 127) return {};
    secret += static_cast<char>(byte);
  }
  return "Bearer " + secret;
}

namespace {
bool loopback_bind(const WritePolicy& policy) {
  boost::system::error_code error;
  const auto address = boost::asio::ip::make_address(policy.address, error);
  return !error && address.is_loopback();
}
/// Writes without credentials: loopback binds, unless a legacy token, --require-token
/// or visitor sandboxes (a public demo, often behind a local proxy) close them.
/// Named tokens alone leave them open.
bool open_writes(const WritePolicy& policy) {
  return loopback_bind(policy) && policy.token.empty() && !policy.require_token && !policy.sandboxes;
}
}  // namespace

std::string write_mode(const WritePolicy& policy) {
  if (open_writes(policy)) return "open";
  if (!policy.token.empty() || !policy.tokens.empty() || policy.token_file || policy.require_token || policy.sandboxes) return "token";
  return "disabled";
}

std::optional<ApiResponse> check_api_write(const ApiRequest& request, const WritePolicy& policy, std::string* actor, ApiAccess* access, std::function<bool()>* authorization_valid) {
  if (access) *access = {};
  if (authorization_valid) *authorization_valid = {};
  if (!request.target.starts_with("/api/") && request.target != "/ws" && !request.target.starts_with("/ws/events")) return {};
  // Rule comparisons and rule-pack validation compute from their body and change
  // nothing, so they take read access; they still pass the origin check of a POST.
  const auto bare = request.target.substr(0, request.target.find('?'));
  const bool computes = request.method == "POST" && (bare == "/api/account/rules-compare" || bare == "/api/rule-packs/validate");
  // HEAD reads what GET does, without the body.
  const bool safe = request.method == "GET" || request.method == "HEAD";
  const bool read = safe || computes;
  // No route takes another method: refuse it here, before any credential or scope
  // check could be skipped for it.
  if (!read && request.method != "POST" && request.method != "PUT" && request.method != "PATCH" && request.method != "DELETE") {
    auto refused = api_error(405, "METHOD_NOT_ALLOWED", "Use GET, HEAD, POST, PUT, PATCH or DELETE");
    refused.allow = allowed_methods(bare);
    if (refused.allow.empty()) refused.allow = "GET, HEAD, POST, PUT, PATCH, DELETE";
    return refused;
  }
  if (request.ambiguous_headers || (!safe && !websocket_origin_allowed(
          request.origin ? std::optional<std::string_view>(*request.origin) : std::nullopt,
          request.host, policy.allowed_origins)))
    return api_error(403, "ORIGIN_REJECTED", "Origin or security headers are ambiguous or not allowed");
  // Webhook signals authenticate with their playbook's own secret in the transport
  // (SignalSecrets::check). A bearer token there would widen what a sender holds.
  if (request.target.starts_with("/api/signals/")) {
    if (!request.authorization.empty())
      return api_error(403, "SIGNAL_BEARER_REJECTED", "Webhook signals use the playbook's signal secret; bearer clients use POST /api/playbooks/{id}/evaluate");
    if (actor) *actor = "signal";
    return {};
  }
  const bool create_sandbox = request.method == "POST" && request.target.substr(0, request.target.find('?')) == "/api/sandboxes";
  // Fill calibration posts a file to analyse and changes nothing, but searches the
  // recorded days: a token with read scope permits it, never an anonymous reader.
  const bool calibration = request.method == "POST" && request.target == "/api/fills/calibration";
  if (create_sandbox && !policy.sandboxes) return api_error(404, "NOT_FOUND", "Sandboxes are not offered");
  // Imported portfolios are someone's outside holdings: admin only, reads included,
  // so they are never public market data. Open loopback writes still reach them.
  const auto route = std::string_view(request.target).substr(0, request.target.find('?'));
  const bool analysis = route == "/api/analysis/portfolios" || route.starts_with("/api/analysis/portfolios/");
  std::vector<std::string> scopes;
  std::string name, sandbox;
  if (!request.authorization.empty()) {
    constexpr std::string_view prefix = "Bearer ";
    const auto matches = [&](const std::string& secret) {
      if (secret.empty() || !request.authorization.starts_with(prefix)) return false;
      const auto supplied = std::string_view(request.authorization).substr(prefix.size());
      std::array<unsigned char, 32> expected{}, actual{};
      unsigned int length = 0;
      const bool hashed = EVP_Digest(secret.data(), secret.size(), expected.data(), &length, EVP_sha256(), nullptr) == 1 &&
          EVP_Digest(supplied.data(), supplied.size(), actual.data(), &length, EVP_sha256(), nullptr) == 1;
      return hashed && CRYPTO_memcmp(expected.data(), actual.data(), expected.size()) == 0;
    };
    if (matches(policy.token)) { name = "legacy"; scopes = {"admin"}; }
    const auto loaded = policy.token_file ? policy.token_file->snapshot() : nullptr;
    for (const auto& token : loaded ? loaded->tokens : policy.tokens) {
      if (matches(token.secret)) {
        name = token.name; scopes = token.scopes;
        if (authorization_valid && policy.token_file)
          *authorization_valid = [file = policy.token_file, token] { return file->valid(token); };
      }
    }
    if (name.empty() && policy.sandboxes && request.authorization.starts_with(prefix)) {
      if (const auto account = policy.sandboxes->authenticate(std::string_view(request.authorization).substr(prefix.size()))) {
        sandbox = *account;
        const NamedToken token{sandbox, {"read", "trade:" + sandbox}, {}};
        name = token.name;
        scopes = token.scopes;
      } else if (request.authorization.starts_with("Bearer sandbox_")) {
        return api_error(403, "SANDBOX_EXPIRED", "This sandbox has expired. Create a new sandbox account.");
      }
    }
    // Reads are public unless --require-token, so a stale token saved in a browser tab
    // cannot hide the market data; writes still reject it.
    if (name.empty() && (!read || policy.require_token || analysis))
      return api_error(403, "WRITE_TOKEN_REQUIRED", "A valid bearer token is required");
  } else if (create_sandbox || (!policy.require_token && read && !analysis) || open_writes(policy)) {
    name = "loopback";
    scopes = {"admin"};
  } else {
    if (!read && write_mode(policy) == "disabled")
      return api_error(403, "WRITE_DISABLED", "A non-loopback bind requires a write token");
    return api_error(403, "WRITE_TOKEN_REQUIRED", "A valid bearer token is required");
  }
  const auto has = [&](std::string_view scope) { return std::find(scopes.begin(), scopes.end(), scope) != scopes.end(); };
  if (analysis && !has("admin")) return api_error(403, "SCOPE_REQUIRED", "Analysis portfolios require an admin token");
  std::string_view path(request.target);
  path = path.substr(0, path.find('?'));
  // The routes read the account through the same parser, so no spelling of the
  // key or value can address an account other than the one checked here.
  const auto addressed = query_account(request.target, sandbox);
  if (!addressed) return api_error(400, "INVALID_REQUEST", "Unknown or invalid query parameter");
  const auto& account = *addressed;
  if (!sandbox.empty()) {
    if (calibration) return api_error(403, "SCOPE_REQUIRED", "Sandbox tokens cannot run fill calibration");
    if (path.starts_with("/api/underlyings/") && path.ends_with("/volatility") && account != sandbox)
      return api_error(403, "SCOPE_REQUIRED", "Event volatility may read only this sandbox's plan calendar");
    const bool market_read = read && (path == "/ws" || path == "/api/status" || path == "/api/accounts" ||
        path == "/api/plans" || path == "/api/calendar/events" || path == "/api/strategy-template" || path == "/api/volatility/scanner" ||
        path == "/api/rule-packs/validate" || path == "/api/underlyings" || path.starts_with("/api/underlyings/"));
    const bool account_read = read && (path == "/ws/events" || path == "/api/notifications/history" || path == "/api/account" || path == "/api/account/equity" ||
        path == "/api/account/pass-odds" || path == "/api/account/rules-compare" || path == "/api/portfolio" || path == "/api/orders" || path.starts_with("/api/orders/") ||
        path == "/api/fills" || path == "/api/fills/quality" || path == "/api/settlements" || path == "/api/risk" || path == "/api/risk/profile" || path == "/api/risk/scenarios" || path == "/api/risk/history" || path == "/api/risk/hedges" || path == "/api/trades" ||
        path == "/api/trades.csv" || path == "/api/fills.csv" || path == "/api/playbooks" || path == "/api/alerts" || path == "/api/stocks/orders");
    if ((!market_read && account != sandbox) || (read && !market_read && !account_read) ||
        (!read && path.starts_with("/api/playbooks")))
      return api_error(403, "SCOPE_REQUIRED", "Sandbox tokens may access only their own account and the demo market");
  }
  const bool replay = path.starts_with("/api/replay/");
  if (replay) path.remove_prefix(11); // leaves /orders, /risk, ...
  else if (path.starts_with("/api/")) path.remove_prefix(4);
  const bool trade = path == "/orders" || path == "/orders/preview" || path == "/orders/cancel" ||
      path.starts_with("/orders/") || path == "/positions/close" || path == "/positions/close/preview" || path == "/positions/exercise" || path == "/stocks/close" || path == "/stocks/trade" || path == "/stocks/trade/preview" ||
      path == "/stocks/orders" || path.starts_with("/stocks/orders/") ||
      path == "/positions/abandon" || path == "/positions/instruction" ||
      // A staged order's send and dismiss; any other path under /playbooks/staged/
      // belongs to a playbook named "staged", as the routes read it.
      (path.starts_with("/playbooks/staged/") && (path.ends_with("/send") || path.ends_with("/dismiss"))) ||
      (path.starts_with("/playbooks/") && path.ends_with("/evaluate")) || path == "/alerts" || path.starts_with("/alerts/") ||
      path == "/trades/group" || path == "/trades/ungroup" ||
      ((path.starts_with("/trades/") || path.starts_with("/days/")) && path.ends_with("/note"));
  const bool history_control = replay && path.starts_with("/history/") &&
      ((request.method == "POST" && path.ends_with("/verify")) ||
       (request.method == "DELETE" && path.substr(9).find('/') == std::string_view::npos));
  const bool replay_settings = replay &&
      ((request.method == "POST" && (path == "/account/reset" || path == "/risk/kill" || path == "/account/cash-flows" || path == "/market/halt")) ||
       (request.method == "PUT" && (path == "/risk/limits" || path == "/risk/guardrails")));
  // A copied order trades every account of its group, so it needs every account's
  // trade scope; the groups themselves are server configuration.
  const bool copy = !replay && (path == "/orders/copy" || path == "/orders/copy/preview");
  const bool groups = !replay && (path == "/account-groups" || path.starts_with("/account-groups/"));
  if (!read && (copy || groups) && !has("admin") && !(copy && has("trade:*")))
    return api_error(403, "SCOPE_REQUIRED", copy ? "Copied orders require trade:* scope" : "Account groups require admin scope");
  const bool permitted = (create_sandbox && sandbox.empty()) || has("admin") || (read ? has("read") || !policy.require_token : calibration ? has("read") :
      ((path == "/replay" || (replay && path == "/packs") || history_control || path == "/backtests" || path.starts_with("/backtests/")) ? has("replay") :
       (replay_settings && has("replay")) || (trade && (replay ? has("replay") : has("trade:*") || has("trade:" + account)))));
  if (!permitted) return api_error(403, "SCOPE_REQUIRED", "Token does not permit this operation");
  if (replay && path.starts_with("/playbooks/") && path.ends_with("/evaluate"))
    return api_error(403, "SIGNAL_LIVE_ONLY", "Playbook evaluation requests address live paper accounts");
  // Reads are labelled admin for anonymous clients; secret management needs real admin.
  if (path.starts_with("/playbooks/") && path.ends_with("/signal-secret") &&
      (replay || !has("admin") || (request.authorization.empty() && !open_writes(policy))))
    return api_error(403, "SCOPE_REQUIRED", "Signal secrets require admin scope");
  const bool admin = has("admin") && !request.authorization.empty();
  if (access) *access = {admin, sandbox, admin || open_writes(policy)};
  if (actor) *actor = name;
  const bool sandbox_account = !sandbox.empty() || (has("admin") && !request.authorization.empty() &&
      policy.sandboxes && policy.sandboxes->active(account, true));
  if (read) return {};
  const bool counted_order = (path == "/orders" || (path.starts_with("/orders/") && path != "/orders/cancel")) &&
      request.method != "DELETE";
  const bool counted_stock_trade = request.method == "POST" &&
      (path == "/stocks/trade" || path == "/stocks/trade/preview" || path == "/stocks/orders" || path == "/stocks/orders/preview");
  // Journaled writes that reduce no risk share the order budget, so a visitor cannot
  // grow a journal or fill the shared inbox with notes, alerts or grouping.
  const bool counted_annotation = request.method != "DELETE" &&
      (path == "/alerts" || path.starts_with("/alerts/") || path == "/trades/group" || path == "/trades/ungroup" ||
       ((path.starts_with("/trades/") || path.starts_with("/days/")) && path.ends_with("/note")));
  if (sandbox_account && (counted_order || counted_stock_trade || counted_annotation)) {
    if (auto rejected = policy.sandboxes->check_order(account)) return rejected;
  } else if (sandbox_account && trade) {
    // Cancels, closes, exercise and the other exits get a budget of their own, so a
    // spent order budget never traps a visitor in a position. They need one: the
    // engine journals an exit it refuses (an unknown order or contract) like any
    // other command, so unlimited no-op exits would grow a journal without end.
    if (auto rejected = policy.sandboxes->check_exit(account)) return rejected;
  }
  if (request.method == "DELETE") {
    if (!request.body.empty()) return api_error(400, "INVALID_REQUEST", "DELETE must have no body");
  } else {
    auto type = request.content_type.substr(0, request.content_type.find(';'));
    while (!type.empty() && type.back() == ' ') type.pop_back();
    for (auto& c : type) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (type != "application/json") return api_error(400, "INVALID_REQUEST", "Content-Type must be application/json");
  }
  return {};
}

std::unique_ptr<WebSocketSlots::Lease> WebSocketSlots::acquire() {
  auto count = active_.load();
  do {
    if (count >= limit_) return nullptr;
  } while (!active_.compare_exchange_weak(count, count + 1));
  try {
    return std::unique_ptr<Lease>(new Lease(*this));
  } catch (...) {
    --active_;
    throw;
  }
}

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

std::string_view mime_type(std::string_view path) {
  const std::size_t dot = path.rfind('.');
  const std::string_view ext = dot == std::string_view::npos ? "" : path.substr(dot);
  if (ext == ".html") return "text/html; charset=utf-8";
  if (ext == ".js" || ext == ".mjs") return "text/javascript; charset=utf-8";
  if (ext == ".css") return "text/css; charset=utf-8";
  if (ext == ".json") return "application/json";
  if (ext == ".svg") return "image/svg+xml";
  if (ext == ".png") return "image/png";
  if (ext == ".ico") return "image/x-icon";
  if (ext == ".woff2") return "font/woff2";
  if (ext == ".woff") return "font/woff";
  if (ext == ".txt") return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

/// Text, scripts, styles, JSON and SVG shrink several times over; images and fonts
/// are compressed already.
bool compressible(std::string_view type) {
  return type.starts_with("text/") || type == "application/json" || type == "image/svg+xml";
}

/// Whether an Accept-Encoding value takes `coding` (RFC 9110 12.5.3): named with a
/// weight above zero, or, when not named, matched by "*" with one.
bool accepts_coding(std::string_view header, std::string_view coding) {
  const auto trim = [](std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
  };
  std::optional<bool> named, any;
  while (!header.empty()) {
    const auto comma = header.find(',');
    const auto item = header.substr(0, comma);
    header = comma == std::string_view::npos ? std::string_view{} : header.substr(comma + 1);
    const auto semicolon = item.find(';');
    const auto name = trim(item.substr(0, semicolon));
    bool weighted = true;
    if (semicolon != std::string_view::npos) {
      const auto parameter = trim(item.substr(semicolon + 1));
      // q=0 in any spelling (0, 0.0, 0.000) refuses the coding.
      if (parameter.size() >= 2 && (parameter[0] == 'q' || parameter[0] == 'Q') && parameter[1] == '=')
        weighted = parameter.substr(2).find_first_not_of("0.") != std::string_view::npos;
    }
    if (beast::iequals(name, coding)) named = weighted;
    else if (name == "*") any = weighted;
  }
  return named ? *named : any.value_or(false);
}

/// The gzip encoding of `bytes` (RFC 1952), or nothing when zlib fails.
std::optional<std::string> gzip(const std::string& bytes) {
  z_stream stream{};
  if (deflateInit2(&stream, Z_BEST_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 9, Z_DEFAULT_STRATEGY) != Z_OK)
    return std::nullopt;
  std::string out(deflateBound(&stream, static_cast<uLong>(bytes.size())), '\0');
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data()));
  stream.avail_in = static_cast<uInt>(bytes.size());
  stream.next_out = reinterpret_cast<Bytef*>(out.data());
  stream.avail_out = static_cast<uInt>(out.size());
  const int status = deflate(&stream, Z_FINISH);
  const auto written = stream.total_out;
  deflateEnd(&stream);
  if (status != Z_STREAM_END) return std::nullopt;
  out.resize(written);
  return out;
}

/// The address a server listens on: an IP address, never a host name.
asio::ip::address listen_address(const std::string& address) {
  boost::system::error_code error;
  const auto ip = asio::ip::make_address(address, error);
  if (error)
    throw std::invalid_argument("--address " + address + " is not an IP address; use one such as 127.0.0.1, ::1 or 0.0.0.0");
  return ip;
}

/// Why the server cannot listen on `address` and `port`, naming the flag to change and
/// its value: --port for a port another server holds, else both.
std::string listen_failure(const std::string& address, unsigned short port, const boost::system::error_code& error) {
  if (error == asio::error::address_in_use)
    return "--port " + std::to_string(port) + " is in use on " + address + ": " + error.message() +
           " (is another openportd running? choose another --port)";
  return "cannot listen on --address " + address + " --port " + std::to_string(port) + ": " + error.message();
}

/// No other page may frame the terminal. A framed copy's requests carry this server's
/// own Origin, so on a loopback bind with open writes a page laid over it could turn a
/// visitor's clicks into orders, resets or a tripped kill switch. Every response says
/// so, and that its Content-Type is not to be guessed from its bytes.
void forbid_framing(http::fields& response) {
  response.set("X-Frame-Options", "DENY");
  response.set("Content-Security-Policy", "frame-ancestors 'none'");
  response.set("X-Content-Type-Options", "nosniff");
}

constexpr std::string_view kHostRejected =
    "Host not allowed: address this server by IP address or localhost, or start it with "
    "--allowed-host for this name";

class Session {
 public:
  virtual ~Session() = default;
  virtual std::future<void> stop() = 0;
};

class Sessions {
 public:
  bool add(const std::shared_ptr<Session>& session) {
    const std::lock_guard lock(mutex_);
    if (stopping_) return false;
    std::erase_if(sessions_, [](const auto& weak) { return weak.expired(); });
    sessions_.push_back(session);
    return true;
  }

  void stop(asio::io_context* local_io = nullptr) {
    std::vector<std::shared_ptr<Session>> active;
    {
      const std::lock_guard lock(mutex_);
      stopping_ = true;
      for (auto& weak : sessions_)
        if (auto session = weak.lock()) active.push_back(session);
    }
    std::vector<std::future<void>> closed;
    for (auto& session : active) closed.push_back(session->stop());
    for (auto& done : closed) {
      if (local_io) {
        while (done.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
          local_io->poll_one();
      }
      done.get();
    }
  }

 private:
  std::mutex mutex_;
  std::vector<std::weak_ptr<Session>> sessions_;
  bool stopping_ = false;
};

class WsSession;

/// Tracks live WebSocket sessions and fans messages out to them.
class Hub {
 public:
  void add(std::weak_ptr<WsSession> session) {
    const std::lock_guard lock(mutex_);
    std::erase_if(sessions_, [](const auto& weak) { return weak.expired(); });
    sessions_.push_back(std::move(session));
  }

  void broadcast(const std::shared_ptr<const std::string>& message);

 private:
  std::mutex mutex_;
  std::vector<std::weak_ptr<WsSession>> sessions_;
};

class WsSession : public Session, public std::enable_shared_from_this<WsSession> {
 public:
  WsSession(tcp::socket&& socket, Hub& hub, std::unique_ptr<WebSocketSlots::Lease> slot, ApiAccess access, std::shared_ptr<Sandboxes> sandboxes, std::function<bool()> authorized,
            std::shared_ptr<Notifications> events = {}, std::string account = {}, std::string source = "live")
      : ws_(std::move(socket)), hub_(hub), slot_(std::move(slot)), access_(std::move(access)), sandboxes_(std::move(sandboxes)), authorized_(std::move(authorized)),
        events_(std::move(events)), account_(std::move(account)), source_(std::move(source)) {
    ws_.read_message_max(kWebSocketMessageMax);
  }
  ~WsSession() override { if (events_ && subscription_) events_->unsubscribe(subscription_); }

  void accept(http::request<http::string_body> request) {
    ws_.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
    if (request[http::field::sec_websocket_protocol].starts_with("openport, openport.token."))
      ws_.set_option(websocket::stream_base::decorator([](websocket::response_type& response) {
        response.set(http::field::sec_websocket_protocol, "openport");
      }));
    ws_.async_accept(request, beast::bind_front_handler(&WsSession::on_accept, shared_from_this()));
  }

  std::future<void> stop() override {
    auto done = std::make_shared<std::promise<void>>();
    auto future = done->get_future();
    asio::post(ws_.get_executor(), [self = shared_from_this(), done] {
      self->open_ = false;
      self->stopped_ = true;
      beast::error_code ignored;
      auto& socket = beast::get_lowest_layer(self->ws_).socket();
      socket.cancel(ignored);
      socket.shutdown(tcp::socket::shutdown_both, ignored);
      socket.close(ignored);
      // The active write owns its buffer until its cancellation handler runs.
      done->set_value();
    });
    return future;
  }

  void send(std::shared_ptr<const std::string> message) {
    asio::post(ws_.get_executor(), [self = shared_from_this(), message = std::move(message)] {
      if (!self->open_) return;
      const bool replay = message->find("\"replay_tick\"") != std::string::npos;
      if (self->sandboxes_ && !self->access_.sandbox.empty()) {
        if (!self->sandboxes_->active(self->access_.sandbox)) { (void)self->stop(); return; }
        if (replay) return;
      }
      const bool idle = self->queue_.empty();
      const std::string_view stream = replay ? "replay_tick" : "tick";
      if (self->sandboxes_)
        self->queue_.push(std::make_shared<const std::string>(sandbox_tick(*message, self->access_)), stream);
      else self->queue_.push(std::move(message), stream);
      if (idle) self->write_next();
    });
  }

 private:
  void on_accept(beast::error_code ec) {
    if (ec || stopped_) return;
    open_ = true;
    if (events_) {
      // The strand writes this after on_accept returns, with the subscription
      // installed. Queue it first so concurrent publications cannot overtake it.
      // A stream may open before its account is created (or its replay starts) and
      // follows it from then on; `exists` lets a client tell a mistyped account.
      event({{"type", "event_stream"}, {"version", 1}, {"account", account_}, {"source", source_},
             {"exists", events_->observed(account_, source_)}});
      subscription_ = events_->subscribe(account_, source_, [weak = weak_from_this()](const nlohmann::json& event) {
        if (auto self = weak.lock()) self->event(event);
      });
    } else hub_.add(weak_from_this());
    read();
  }

  void event(const nlohmann::json& event) {
    // Bound queued producer work as well as socket writes. Ticks may coalesce;
    // losing one fill silently is not acceptable, so close an overflowing stream.
    const std::lock_guard lock(event_mutex_);
    if (event_overflow_) return;
    if (event_queue_.size() >= 256) {
      event_overflow_ = true;
      (void)stop();
      return;
    }
    const bool idle = event_queue_.empty();
    event_queue_.push_back(std::make_shared<const std::string>(event.dump()));
    if (idle) asio::post(ws_.get_executor(), [self = shared_from_this()] { self->write_event(); });
  }

  /// A sandbox token's event stream lasts while its sandbox does. A sandbox's events
  /// go to no other stream but an authenticated admin's; the upgrade refuses the rest.
  bool may_follow() const {
    if (!access_.sandbox.empty()) return sandboxes_->active(access_.sandbox);
    return access_.admin || !sandboxes_->contains(account_);
  }

  void write_event() {
    if (!open_ || stopped_) return;
    if ((authorized_ && !authorized_()) || (sandboxes_ && !may_follow())) {
      (void)stop(); return;
    }
    std::shared_ptr<const std::string> message;
    { const std::lock_guard lock(event_mutex_); message = event_queue_.front(); }
    ws_.text(true);
    ws_.async_write(asio::buffer(*message), [self = shared_from_this(), message](beast::error_code ec, std::size_t) {
      if (ec || self->stopped_) { self->open_ = false; return; }
      bool more;
      { const std::lock_guard lock(self->event_mutex_); self->event_queue_.pop_front(); more = !self->event_queue_.empty(); }
      if (more) self->write_event();
    });
  }

  void read() {
    ws_.async_read(buffer_, beast::bind_front_handler(&WsSession::on_read, shared_from_this()));
  }

  void on_read(beast::error_code ec, std::size_t) {
    if (ec || stopped_) {
      open_ = false;
      return;
    }
    buffer_.consume(buffer_.size());  // clients have nothing to say yet
    read();
  }

  void write_next() {
    if (authorized_ && !authorized_()) { (void)stop(); return; }
    ws_.text(true);
    ws_.async_write(asio::buffer(*queue_.front()),
                    beast::bind_front_handler(&WsSession::on_write, shared_from_this()));
  }

  void on_write(beast::error_code ec, std::size_t) {
    if (ec || stopped_) {
      open_ = false;
      queue_.clear();
      return;
    }
    queue_.pop();
    if (!queue_.empty()) write_next();
  }

  websocket::stream<beast::tcp_stream> ws_;
  beast::flat_buffer buffer_;
  Hub& hub_;
  std::unique_ptr<WebSocketSlots::Lease> slot_;
  TickQueue queue_;
  ApiAccess access_;
  std::shared_ptr<Sandboxes> sandboxes_;
  std::function<bool()> authorized_;
  std::shared_ptr<Notifications> events_;
  std::string account_, source_;
  std::uint64_t subscription_ = 0;
  std::mutex event_mutex_;
  std::deque<std::shared_ptr<const std::string>> event_queue_;
  bool event_overflow_ = false;
  bool stopped_ = false;
  bool open_ = false;
};

void Hub::broadcast(const std::shared_ptr<const std::string>& message) {
  const std::lock_guard lock(mutex_);
  std::erase_if(sessions_, [&](const std::weak_ptr<WsSession>& weak) {
    const auto session = weak.lock();
    if (!session) return true;
    session->send(message);
    return false;
  });
}

/// Whether the server's io_context still accepts work. Completions can outlive the
/// server (an engine thread, a worker, or a pending handler destroyed with the
/// io_context), so they post to a session only while this says so.
struct ServerLife {
  std::mutex mutex;
  bool alive = true;
};

struct Shared {
  std::filesystem::path web_root;
  std::shared_ptr<ServerLife> life = std::make_shared<ServerLife>();
  AsyncApiHandler api;
  std::chrono::steady_clock::duration read_timeout;
  WritePolicy write_policy;
  Hub hub;
  std::shared_ptr<Notifications> events;
  std::shared_ptr<SignalSecrets> signals = std::make_shared<SignalSecrets>();
  WebSocketSlots slots;
  Sessions sessions;
  std::vector<std::string> allowed_origins;
  std::vector<std::string> allowed_hosts;
  /// Open HTTP connections, idle ones included; each holds a descriptor until read_timeout.
  std::atomic<std::size_t> http_sessions{0};
  std::size_t http_session_max = kHttpSessionMax;
  std::chrono::steady_clock::duration header_timeout = kHttpHeaderTimeout;
  /// Connections that have sent no whole request header yet, by the order they came in.
  std::mutex silent_mutex;
  std::map<std::uint64_t, std::weak_ptr<Session>> silent;
  std::uint64_t accepted = 0;
  /// WebServer::set_private_directories' as JSON prints them, longest first, each ending in '/'.
  std::vector<std::string> private_directories;

  /// `text` with those directories cut from the paths it quotes.
  std::string without_directories(std::string text) const {
    for (const auto& directory : private_directories)
      for (auto at = text.find(directory); at != std::string::npos; at = text.find(directory, at)) text.erase(at, directory.size());
    return text;
  }

  std::uint64_t add_silent(const std::shared_ptr<Session>& session) {
    const std::lock_guard lock(silent_mutex);
    silent.emplace(++accepted, session);
    return accepted;
  }
  void remove_silent(std::uint64_t number) {
    const std::lock_guard lock(silent_mutex);
    silent.erase(number);
  }
  /// Closes the oldest silent connection; false when every one has sent a header.
  bool close_oldest_silent() {
    std::shared_ptr<Session> oldest;
    {
      const std::lock_guard lock(silent_mutex);
      while (!oldest && !silent.empty()) {
        oldest = silent.begin()->second.lock();
        silent.erase(silent.begin());
      }
    }
    if (oldest) (void)oldest->stop();
    return oldest != nullptr;
  }
  /// Each static file's gzip encoding, kept while the file keeps its size and time.
  struct Gzipped {
    std::filesystem::file_time_type time;
    std::uintmax_t size = 0;
    std::shared_ptr<const std::string> bytes;
  };
  std::mutex gzipped_mutex;
  std::map<std::filesystem::path, Gzipped> gzipped;
};

class HttpSession : public Session, public std::enable_shared_from_this<HttpSession> {
 public:
  HttpSession(tcp::socket&& socket, Shared& shared) : stream_(std::move(socket)), shared_(shared) { ++shared_.http_sessions; }
  ~HttpSession() override {
    shared_.remove_silent(number_);
    --shared_.http_sessions;
  }

  void run() {
    if (!shared_.sessions.add(shared_from_this())) return;
    number_ = shared_.add_silent(shared_from_this());
    asio::dispatch(stream_.get_executor(),
                   beast::bind_front_handler(&HttpSession::read, shared_from_this()));
  }

  std::future<void> stop() override {
    auto done = std::make_shared<std::promise<void>>();
    auto future = done->get_future();
    asio::post(stream_.get_executor(), [self = shared_from_this(), done] {
      self->stopped_ = true;
      if (self->cancelled_) self->cancelled_->store(true);
      {
        const std::lock_guard lock(self->completion_gate_->mutex);
        self->completion_gate_->session.reset();
      }
      self->awaiting_.reset();
      self->close();
      done->set_value();
    });
    return future;
  }

 private:
  /// Waits for a kept-alive connection's next request, for up to read_timeout: only once
  /// it begins is its header due.
  void next() {
    if (stopped_ || buffer_.size() > 0) return read();
    stream_.expires_after(shared_.read_timeout);
    stream_.async_read_some(buffer_.prepare(4096), [self = shared_from_this()](beast::error_code ec, std::size_t bytes) {
      if (ec) return self->close();
      self->buffer_.commit(bytes);
      self->read();
    });
  }

  void read() {
    if (stopped_) return;
    parser_.emplace();
    // The header is checked against the larger limit; on_header narrows it by route.
    body_limit_ = kBodyLimit;
    parser_->body_limit(kImportBodyLimit);
    stream_.expires_after(std::min(shared_.header_timeout, shared_.read_timeout));
    http::async_read_header(stream_, buffer_, *parser_,
                            beast::bind_front_handler(&HttpSession::on_header, shared_from_this()));
  }

  /// A broker's positions export is larger than any other body; the import still
  /// caps it at kAnalysisMaxHoldings.
  static bool portfolio_import(const http::request<http::string_body>& header) {
    const auto target = std::string_view(header.target().data(), header.target().size());
    return header.method() == http::verb::post && target.substr(0, target.find('?')) == "/api/analysis/portfolios";
  }

  void on_header(beast::error_code ec, std::size_t bytes) {
    if (stopped_ || ec) return on_read(ec, bytes);
    shared_.remove_silent(number_);
    stream_.expires_after(shared_.read_timeout);
    const auto& header = parser_->get();
    if (portfolio_import(header)) {
      // Only a request this server would take may send that much: anyone else is
      // answered from the header, before the body is read, and the connection closes.
      // Otherwise every connection could hold 4 MiB until its read timed out.
      auto rejection = host_refused(header) ? std::optional(api_error(403, "HOST_REJECTED", std::string(kHostRejected)))
                                            : check_api_write(api_request(header), shared_.write_policy);
      if (rejection) return send_api(std::move(*rejection), header.version(), false);
      body_limit_ = kImportBodyLimit;
    } else {
      // A declared length is checked once, at the header; chunks against the new limit.
      if (const auto length = parser_->content_length(); length && *length > kBodyLimit)
        return on_read(http::error::body_limit, 0);
      parser_->body_limit(kBodyLimit);
    }
    http::async_read(stream_, buffer_, *parser_,
                     beast::bind_front_handler(&HttpSession::on_read, shared_from_this()));
  }

  void on_read(beast::error_code ec, std::size_t) {
    if (stopped_ || ec == http::error::end_of_stream) return close();
    if (ec == http::error::body_limit) {
      // A declared length past even the import's 4 MiB fails as the header is read,
      // before on_header has chosen the route's limit: the request line names it.
      const bool importing = body_limit_ == kImportBodyLimit || portfolio_import(parser_->get());
      send_api(api_error(400, "INVALID_REQUEST", importing ? "Body exceeds 4 MiB" : "Body exceeds 64 KiB"), 11, false);
      return;
    }
    if (ec) return;
    // Reading is complete. Engine work may take longer than the read budget.
    stream_.expires_never();
    http::request<http::string_body> request = parser_->release();

    // Before anything is served: a DNS-rebinding page addresses the server by a name
    // its attacker controls.
    if (host_refused(request)) {
      const std::string reason(kHostRejected);
      if (request.target().starts_with("/api/"))
        return send_api(api_error(403, "HOST_REJECTED", reason), request.version(), false,
                        request.method() == http::verb::head);
      return reject_upgrade(request, http::status::forbidden, reason);
    }

    if (websocket::is_upgrade(request)) {
      const std::string target(request.target());
      const auto path = std::string_view(target).substr(0, target.find('?'));
      const bool event_stream = path == "/ws/events";
      // Every upgrade is answered: an unknown path or a query /ws does not take gets
      // its status, not a connection closed without a word.
      if (path != "/ws" && !event_stream)
        return reject_upgrade(request, http::status::not_found, "No WebSocket endpoint at this path; use /ws or /ws/events");
      if (!event_stream && path.size() != target.size())
        return reject_upgrade(request, http::status::bad_request, "/ws takes no query parameters");
      {
        const auto origin = request.find(http::field::origin);
        const auto origin_value = origin == request.end()
                                      ? std::nullopt
                                      : std::optional<std::string_view>(origin->value());
        if (request.count(http::field::origin) > 1 || request.count(http::field::host) != 1 ||
            !websocket_origin_allowed(origin_value, request[http::field::host],
                                      shared_.allowed_origins)) {
          return reject_upgrade(request, http::status::forbidden,
                                "WebSocket Origin does not match Host");
        }
        ApiRequest auth{"GET", target};
        const auto authorization = websocket_authorization(request[http::field::authorization], request[http::field::sec_websocket_protocol]);
        auth.authorization = authorization.value_or("");
        auth.ambiguous_headers = !authorization || request.count(http::field::authorization) > 1 ||
                                 request.count(http::field::sec_websocket_protocol) > 1;
        std::function<bool()> authorized;
        // A token, scope or query check refuses an upgrade as it would the REST read:
        // a malformed account is 400 INVALID_REQUEST there, not 403, and JSON.
        if (auto rejection = check_api_write(auth, shared_.write_policy, nullptr, &auth.access, &authorized))
          return refuse_upgrade(request, *rejection);
        std::string account, source = "live";
        if (event_stream) {
          const auto question = target.find('?');
          const auto query = query_parameters(question == std::string::npos ? std::string_view{} : std::string_view(target).substr(question + 1));
          if (!query || !query->contains("version") || query->at("version") != "1" ||
              std::any_of(query->begin(), query->end(), [](const auto& item) { return item.first != "version" && item.first != "account" && item.first != "source"; }))
            return reject_upgrade(request, http::status::bad_request, "Use version=1, account and source=live|replay");
          if (query->contains("source")) source = query->at("source");
          if ((source != "live" && source != "replay") || (!auth.access.sandbox.empty() && source != "live"))
            return reject_upgrade(request, http::status::forbidden, "Event source unavailable");
          account = *query_account(target, auth.access.sandbox);
          // As on REST (sandbox_visibility): a visitor's sandbox, and so its fills and
          // orders, is seen only with its own token or an authenticated admin's.
          if (const auto& sandboxes = shared_.write_policy.sandboxes;
              sandboxes && auth.access.sandbox != account && !auth.access.admin && sandboxes->contains(account))
            return refuse_upgrade(request, api_error(404, "UNKNOWN_ACCOUNT", "Unknown paper account"));
          if (!shared_.events) return reject_upgrade(request, http::status::service_unavailable, "Event channel unavailable");
        }
        auto slot = shared_.slots.acquire();
        // Sessions free up as other clients disconnect: ask this one to retry.
        if (!slot)
          return reject_upgrade(request, http::status::service_unavailable,
                                "WebSocket session limit reached (" + std::to_string(shared_.slots.limit()) +
                                " open sessions); retry later", kWebSocketRetrySeconds);
        stream_.expires_never();
        auto session =
            std::make_shared<WsSession>(stream_.release_socket(), shared_.hub, std::move(slot), std::move(auth.access), shared_.write_policy.sandboxes, std::move(authorized),
                event_stream ? shared_.events : nullptr, std::move(account), std::move(source));
        // During shutdown an upgrade must not escape the registry's close barrier.
        if (shared_.sessions.add(session)) session->accept(std::move(request));
      }
      return;
    }
    if (request.target().starts_with("/api/")) {
      handle_api_request(request);
      return;
    }
    respond(serve_file(request, std::string(request.target())));
  }

  void reject_upgrade(const http::request<http::string_body>& request, http::status status,
                      std::string reason, int retry_after = 0) {
    http::response<http::string_body> response{status, request.version()};
    response.set(http::field::content_type, "text/plain; charset=utf-8");
    forbid_framing(response);
    if (retry_after > 0) response.set(http::field::retry_after, std::to_string(retry_after));
    response.keep_alive(false);
    response.body() = std::move(reason);
    response.prepare_payload();
    respond(http::message_generator(std::move(response)));
  }

  /// Refuses an upgrade that an API check refused, as the REST routes answer it: with
  /// its status and its JSON error.
  void refuse_upgrade(const http::request<http::string_body>& request, const ApiResponse& refusal) {
    http::response<http::string_body> response{static_cast<http::status>(refusal.status), request.version()};
    response.set(http::field::content_type, refusal.content_type);
    forbid_framing(response);
    if (refusal.retry_after > 0) response.set(http::field::retry_after, std::to_string(refusal.retry_after));
    response.keep_alive(false);
    response.body() = refusal.body;
    response.prepare_payload();
    respond(http::message_generator(std::move(response)));
  }

  /// Answers `api`; to a HEAD request, with the headers a GET gets and no body.
  void send_api(ApiResponse api, unsigned version, bool keep_alive, bool head = false) {
    if (stopped_) return;
    const auto decorate = [&](auto& response) {
      response.set(http::field::content_type, api.content_type);
      if (!api.download.empty()) response.set(http::field::content_disposition, "attachment; filename=\"" + api.download + "\"");
      response.set(http::field::cache_control, "no-store");
      forbid_framing(response);
      if (api.retry_after > 0) response.set(http::field::retry_after, std::to_string(api.retry_after));
      if (!api.allow.empty()) response.set(http::field::allow, api.allow);
      response.keep_alive(keep_alive);
    };
    if (head) {
      // Otherwise the body would follow on a kept-alive connection, where the client
      // reads it as the start of the next response.
      http::response<http::empty_body> response{static_cast<http::status>(api.status), version};
      decorate(response);
      response.content_length(api.body.size());
      return respond(http::message_generator(std::move(response)));
    }
    http::response<http::string_body> response{static_cast<http::status>(api.status), version};
    decorate(response);
    response.body() = std::move(api.body);
    response.prepare_payload();
    respond(http::message_generator(std::move(response)));
  }

  ApiResponse signal_secret(const ApiRequest& api, const std::string& playbook) {
    const auto question = api.target.find('?');
    const auto pairs = query_parameters(question == std::string::npos ? std::string_view{} : std::string_view(api.target).substr(question + 1));
    const auto account = query_account(api.target);
    if (!pairs || !account || std::any_of(pairs->begin(), pairs->end(), [](const auto& item) { return item.first != "account"; }))
      return api_error(400, "INVALID_REQUEST", "Only account=ID is accepted");
    if (shared_.write_policy.sandboxes && shared_.write_policy.sandboxes->active(*account))
      return api_error(403, "SCOPE_REQUIRED", "Sandbox accounts do not take signal secrets");
    if (api.method == "GET") return shared_.signals->describe(playbook, *account);
    if (api.method == "DELETE" && api.body.empty()) return shared_.signals->revoke(playbook, *account);
    if (api.method == "POST" && (api.body.empty() || api.body == "{}")) return shared_.signals->issue(playbook, *account);
    if (api.method == "GET" || api.method == "POST" || api.method == "DELETE")
      return api_error(400, "INVALID_REQUEST", "Use POST (issue or rotate, empty body), GET or DELETE");
    auto refused = api_error(405, "METHOD_NOT_ALLOWED", "Use POST (issue or rotate, empty body), GET or DELETE");
    refused.allow = "GET, HEAD, POST, DELETE";
    return refused;
  }

  /// Clients without Host (HTTP/1.0) are not browsers; any other Host must name this
  /// server by an address, localhost or a name allowed on purpose (host_allowed).
  bool host_refused(const http::request<http::string_body>& request) const {
    return request.count(http::field::host) > 1 ||
           (request.count(http::field::host) == 1 &&
            !host_allowed(request[http::field::host], shared_.allowed_origins, shared_.allowed_hosts));
  }

  /// The request as the API sees it; from a header alone its body is empty.
  ApiRequest api_request(const http::request<http::string_body>& request) {
    ApiRequest api{std::string(request.method_string()), std::string(request.target())};
    api.body = request.body();
    api.content_type = std::string(request[http::field::content_type]);
    api.host = std::string(request[http::field::host]);
    api.authorization = std::string(request[http::field::authorization]);
    if (request.count(http::field::origin)) api.origin = std::string(request[http::field::origin]);
    api.ambiguous_headers = request.count(http::field::origin) > 1 || request.count(http::field::host) != 1 ||
                            request.count(http::field::authorization) > 1 || request.count(http::field::content_type) > 1;
    if (api.target.starts_with("/api/signals/")) {
      api.signal_timestamp = std::string(request["X-OpenPort-Timestamp"]);
      api.signal_signature = std::string(request["X-OpenPort-Signature"]);
      const auto forwarded = request.count("X-Forwarded-Proto") == 1 ? std::string(request["X-Forwarded-Proto"]) : std::string();
      const bool https = beast::iequals(forwarded, "https");
      beast::error_code peer_error;
      const auto peer = stream_.socket().remote_endpoint(peer_error);
      // openportd serves plain HTTP. With --client-ip-header the operator declared a
      // trusted proxy, which must also set X-Forwarded-Proto; otherwise only a loopback
      // peer that does not report a plain-HTTP original hop counts as secure.
      api.signal_secure = request.count("X-Forwarded-Proto") <= 1 && (shared_.write_policy.client_ip_header.empty()
          ? !peer_error && peer.address().is_loopback() && (forwarded.empty() || https) : https);
      api.ambiguous_headers = api.ambiguous_headers || request.count("X-OpenPort-Signature") > 1 ||
                              request.count("X-OpenPort-Timestamp") > 1 || request.count("X-Forwarded-Proto") > 1;
    }
    if (shared_.write_policy.sandboxes) {
      const auto& header = shared_.write_policy.client_ip_header;
      beast::error_code peer_error;
      const auto peer = stream_.socket().remote_endpoint(peer_error);
      api.client_ip = sandbox_client_ip(peer_error ? "unknown" : peer.address().to_string(), header,
          header.empty() ? std::string_view{} : std::string_view(request[header]),
          !header.empty() && request.count(header) > 1);
    }
    return api;
  }

  void handle_api_request(const http::request<http::string_body>& request) {
    ApiRequest api = api_request(request);
    // A HEAD request is a GET answered without its body: every route sees GET.
    const bool head = request.method() == http::verb::head;
    if (head) api.method = "GET";
    if (auto rejection = check_api_write(api, shared_.write_policy, &api.actor, &api.access))
      return send_api(std::move(*rejection), request.version(), request.keep_alive(), head);
    // One check for every route: no handler sees a body it cannot parse, print or
    // copy within an HTTP thread's stack.
    if (api.method == "POST" || api.method == "PUT" || api.method == "PATCH") {
      if (auto rejection = check_request_json(api.body))
        return send_api(std::move(*rejection), request.version(), request.keep_alive());
    }
    if (api.target.starts_with("/api/signals/")) {
      if (auto rejection = shared_.signals->check(api))
        return send_api(std::move(*rejection), request.version(), request.keep_alive(), head);
      api.signal_verified = true;
    }
    if (const auto path = api.target.substr(0, api.target.find('?'));
        path.starts_with("/api/playbooks/") && path.ends_with("/signal-secret"))
      return send_api(signal_secret(api, path.substr(15, path.size() - 15 - 14)), request.version(), request.keep_alive(), head);
    if (api.method == "POST" && api.target.substr(0, api.target.find('?')) == "/api/tokens/reload") {
      if (api.target != "/api/tokens/reload")
        return send_api(api_error(400, "INVALID_REQUEST", "Unknown query parameter"), request.version(), request.keep_alive());
      const auto body = nlohmann::json::parse(api.body.empty() ? "{}" : api.body, nullptr, false);
      if (!body.is_object() || !body.empty())
        return send_api(api_error(400, "INVALID_REQUEST", "Expected an empty object"), request.version(), request.keep_alive());
      return send_api(shared_.write_policy.token_file ? shared_.write_policy.token_file->reload()
          : api_error(409, "TOKENS_UNCONFIGURED", "No token file configured"), request.version(), request.keep_alive());
    }
    completion_gate_ = std::make_shared<CompletionGate>();
    awaiting_ = shared_from_this();
    {
      const std::lock_guard lock(completion_gate_->mutex);
      completion_gate_->session = awaiting_;
    }
    // The gate severs late engine completions during stop. No executor or socket
    // may outlive the server's io_context, even when a command is still queued.
    auto deliver = [gate = completion_gate_, life = shared_.life, version = request.version(), keep_alive = request.keep_alive(), head,
                     token_file = shared_.write_policy.token_file, status = api.target == "/api/status",
                     paths = api.access.server_paths](ApiResponse response) {
      if (status && token_file && response.status == 200) {
        const auto loaded = token_file->snapshot();
        auto body = nlohmann::json::parse(response.body);
        body["tokens"] = {{"loaded_at", loaded->loaded_at}, {"count", loaded->tokens.size()}};
        response.body = body.dump();
      }
      const std::lock_guard alive(life->mutex);
      if (!life->alive) return;
      const std::lock_guard lock(gate->mutex);
      const auto self = gate->session.lock();
      if (!self) return;
      gate->session.reset();
      if (!paths) response.body = self->shared_.without_directories(std::move(response.body));
      asio::post(self->stream_.get_executor(), [self, response = std::move(response), version, keep_alive, head]() mutable {
        self->awaiting_.reset();
        self->stop_watching();
        self->send_api(std::move(response), version, keep_alive, head);
      });
    };
    // A handler that drops its completion without calling it (an exception on the
    // engine thread, say) would hold this session, and one of the capped session
    // slots, forever: the last copy's destruction answers 500 instead.
    auto answer = std::make_shared<Answer<decltype(deliver)>>(std::move(deliver));
    auto complete = [answer](ApiResponse response) { answer->send(std::move(response)); };
    cancelled_ = std::make_shared<std::atomic_bool>(false);
    api.cancelled = cancelled_;
    watch_disconnect(cancelled_);
    try { shared_.api(api, complete); }
    catch (const std::exception&) { complete(api_error(500, "INTERNAL_ERROR", "Internal error")); }
  }

  http::message_generator serve_file(const http::request<http::string_body>& request,
                                     std::string target) {
    auto text = [&](http::status status, std::string_view body) {
      http::response<http::string_body> response{status, request.version()};
      response.set(http::field::content_type, "text/plain; charset=utf-8");
      if (status == http::status::method_not_allowed) response.set(http::field::allow, "GET, HEAD");
      forbid_framing(response);
      response.keep_alive(request.keep_alive());
      response.body() = std::string(body);
      response.prepare_payload();
      return http::message_generator(std::move(response));
    };
    if (request.method() != http::verb::get && request.method() != http::verb::head) {
      return text(http::status::method_not_allowed, "method not allowed\n");
    }
    const StaticFile resolved = resolve_static_file(shared_.web_root, target);
    if (resolved.status != 200)
      return text(static_cast<http::status>(resolved.status), resolved.reason);
    const auto& file = resolved.path;
    const auto type = mime_type(file.string());
    const bool fingerprinted = target.starts_with("/assets/");
    const bool head = request.method() == http::verb::head;
    const auto decorate = [&](auto& response) {
      response.set(http::field::content_type, type);
      forbid_framing(response);
      // Built assets carry a content hash in their name and never change; the shell must.
      response.set(http::field::cache_control, fingerprinted ? "public, max-age=31536000, immutable" : "no-cache");
      // Caches keep the encoded and the plain copy apart.
      if (compressible(type)) response.set(http::field::vary, "Accept-Encoding");
      response.keep_alive(request.keep_alive());
    };

    // Text goes gzipped to a client that takes it: the terminal's script in under a
    // third of its bytes.
    if (compressible(type) && accepts_coding(request[http::field::accept_encoding], "gzip")) {
      if (const auto encoded = gzipped(file)) {
        if (head) {
          http::response<http::empty_body> response{http::status::ok, request.version()};
          decorate(response);
          response.set(http::field::content_encoding, "gzip");
          response.content_length(encoded->size());
          return response;
        }
        http::response<http::string_body> response{http::status::ok, request.version()};
        decorate(response);
        response.set(http::field::content_encoding, "gzip");
        response.body() = *encoded;
        response.prepare_payload();
        return response;
      }
    }

    beast::error_code open_error;
    http::file_body::value_type body;
    body.open(file.string().c_str(), beast::file_mode::scan, open_error);
    if (open_error) return text(http::status::internal_server_error, "cannot read file\n");
    const auto size = body.size();
    if (head) {
      http::response<http::empty_body> response{http::status::ok, request.version()};
      decorate(response);
      response.content_length(size);
      return response;
    }
    http::response<http::file_body> response{std::piecewise_construct,
                                             std::make_tuple(std::move(body)),
                                             std::make_tuple(http::status::ok, request.version())};
    decorate(response);
    response.content_length(size);
    return response;
  }

  /// `file`'s gzip encoding, compressed on its first request and kept while the file
  /// is unchanged; null for a small or very large file, or one that does not shrink.
  std::shared_ptr<const std::string> gzipped(const std::filesystem::path& file) {
    constexpr std::uintmax_t kSmallest = 1024, kLargest = 64 * 1024 * 1024;
    std::error_code error;
    const auto time = std::filesystem::last_write_time(file, error);
    if (error) return nullptr;
    const auto size = std::filesystem::file_size(file, error);
    if (error || size < kSmallest || size > kLargest) return nullptr;
    const std::lock_guard lock(shared_.gzipped_mutex);
    auto& entry = shared_.gzipped[file];
    if (entry.time == time && entry.size == size) return entry.bytes;
    std::ifstream input(file, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(input), {});
    if (input.bad() || bytes.size() != size) return nullptr;  // unreadable, or changed while read
    auto encoded = gzip(bytes);
    entry = {time, size, encoded && encoded->size() < bytes.size() ? std::make_shared<const std::string>(std::move(*encoded)) : nullptr};
    return entry.bytes;
  }

  /// While a response is awaited nothing reads the socket, so a wait for it to turn
  /// readable notices a client that has gone: readable with nothing to read is its
  /// close (or reset). A pipelined next request ends the watch without cancelling.
  void watch_disconnect(const std::shared_ptr<std::atomic_bool>& cancelled) {
    stream_.socket().async_wait(tcp::socket::wait_read, [self = shared_from_this(), cancelled](beast::error_code ec) {
      if (ec == asio::error::operation_aborted) return;
      if (!ec) {
        beast::error_code error;
        if (self->stream_.socket().available(error) > 0 && !error) return;
      }
      cancelled->store(true);
    });
  }
  void stop_watching() {
    cancelled_.reset();
    beast::error_code ignored;
    stream_.socket().cancel(ignored);  // only the disconnect wait is outstanding
  }

  void respond(http::message_generator&& message) {
    const bool keep_alive = message.keep_alive();
    outgoing_.emplace(std::move(message));
    write_some(keep_alive);
  }

  /// Writes the outgoing response a piece at a time. Each piece gets 60 seconds, not
  /// the whole response: a client on a slow link receives a large asset whole, and a
  /// client that stops reading is still cut off.
  void write_some(bool keep_alive) {
    beast::error_code error;
    const auto buffers = outgoing_->prepare(error);
    if (error) {
      outgoing_.reset();
      return close();
    }
    stream_.expires_after(std::chrono::seconds(60));
    stream_.async_write_some(buffers, [self = shared_from_this(), keep_alive](beast::error_code ec, std::size_t written) {
      if (ec) {
        self->outgoing_.reset();
        return;
      }
      self->outgoing_->consume(written);
      if (!self->outgoing_->is_done()) return self->write_some(keep_alive);
      self->outgoing_.reset();
      if (!keep_alive) return self->close();
      self->next();
    });
  }

  void close() {
    beast::error_code ignored;
    stream_.socket().cancel(ignored);
    stream_.socket().shutdown(tcp::socket::shutdown_both, ignored);
    stream_.socket().close(ignored);
  }

  struct CompletionGate {
    std::mutex mutex;
    std::weak_ptr<HttpSession> session;
  };
  /// Delivers a request's response once: the first send, or 500 when the last
  /// reference goes without one.
  template <class Deliver> class Answer {
   public:
    explicit Answer(Deliver deliver) : deliver_(std::move(deliver)) {}
    Answer(const Answer&) = delete;
    Answer& operator=(const Answer&) = delete;
    ~Answer() {
      try { send(api_error(500, "INTERNAL_ERROR", "Internal error: the request was dropped without a response")); } catch (...) {}
    }
    void send(ApiResponse response) {
      if (sent_.exchange(true)) return;
      deliver_(std::move(response));
    }
   private:
    Deliver deliver_;
    std::atomic_bool sent_{false};
  };
  std::shared_ptr<CompletionGate> completion_gate_ = std::make_shared<CompletionGate>();
  std::shared_ptr<HttpSession> awaiting_;
  std::shared_ptr<std::atomic_bool> cancelled_;  ///< The awaited request's, until it completes.
  beast::tcp_stream stream_;
  beast::flat_buffer buffer_;
  static constexpr std::uint64_t kBodyLimit = 64 * 1024;
  static constexpr std::uint64_t kImportBodyLimit = 4 * 1024 * 1024;
  std::optional<http::request_parser<http::string_body>> parser_;
  std::optional<http::message_generator> outgoing_;  ///< the response being written
  std::uint64_t body_limit_ = kBodyLimit;
  std::uint64_t number_ = 0;  ///< Its place in Shared::silent until it sends a header.
  Shared& shared_;
  bool stopped_ = false;
};

class Listener : public std::enable_shared_from_this<Listener> {
 public:
  Listener(asio::io_context& io, const tcp::endpoint& endpoint, Shared& shared)
      : io_(io), acceptor_(asio::make_strand(io)), shared_(shared) {
    acceptor_.open(endpoint.protocol());
    acceptor_.set_option(asio::socket_base::reuse_address(true));
    acceptor_.bind(endpoint);
    acceptor_.listen(asio::socket_base::max_listen_connections);
    port_ = acceptor_.local_endpoint().port();
  }

  void accept() {
    acceptor_.async_accept(asio::make_strand(io_),
                           beast::bind_front_handler(&Listener::on_accept, shared_from_this()));
  }

  [[nodiscard]] unsigned short port() const noexcept { return port_; }

  std::future<void> close() {
    auto done = std::make_shared<std::promise<void>>();
    auto future = done->get_future();
    asio::post(acceptor_.get_executor(), [self = shared_from_this(), done] {
      beast::error_code ignored;
      self->acceptor_.close(ignored);
      self->retry_.cancel();
      done->set_value();
    });
    return future;
  }

 private:
  void on_accept(beast::error_code ec, tcp::socket socket) {
    if (!acceptor_.is_open()) return;
    if (ec) {
      // Out of descriptors (or another accept failure) the listening socket stays
      // readable; retrying at once would spin. Wait for connections to close.
      retry_.expires_after(std::chrono::milliseconds(100));
      retry_.async_wait([self = shared_from_this()](beast::error_code) { if (self->acceptor_.is_open()) self->accept(); });
      return;
    }
    // Beyond the cap a connection takes the place of the oldest that has sent no request,
    // so silent ones cannot keep others out, or is closed at once rather than held idle.
    if (shared_.http_sessions.load() >= shared_.http_session_max && !shared_.close_oldest_silent()) {
      beast::error_code ignored;
      socket.close(ignored);
    } else {
      std::make_shared<HttpSession>(std::move(socket), shared_)->run();
    }
    accept();
  }

  asio::io_context& io_;
  tcp::acceptor acceptor_;
  asio::steady_timer retry_{acceptor_.get_executor()};
  Shared& shared_;
  unsigned short port_ = 0;
};

}  // namespace

struct WebServer::Impl {
  // Declared in this order so the io_context (and every pending session in it) is
  // destroyed before the state those sessions refer to.
  Shared shared;
  std::string address;
  unsigned short requested_port;
  asio::io_context io;
  std::shared_ptr<Listener> listener;
  std::vector<std::thread> threads;
  bool started = false;
  std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work;
};

void check_port(const std::string& address, unsigned short port) {
  boost::system::error_code parse_error;
  const auto ip = asio::ip::make_address(address, parse_error);
  if (parse_error) return;  // WebServer::start refuses it, naming --address
  const tcp::endpoint endpoint{ip, port};
  asio::io_context io;
  tcp::acceptor acceptor(io);
  boost::system::error_code error;
  acceptor.open(endpoint.protocol(), error);
  // As the listener binds: a port another socket only waits to close is free.
  if (!error) acceptor.set_option(asio::socket_base::reuse_address(true), error);
#ifdef SO_REUSEPORT
  // Two servers starting at once may check the same port together, which macOS refuses
  // without this: the checks share it with each other, never with a server listening on
  // it, which does not set it.
  if (!error) {
    const int shared_port = 1;
    if (::setsockopt(acceptor.native_handle(), SOL_SOCKET, SO_REUSEPORT, &shared_port, sizeof shared_port) != 0)
      error = boost::system::error_code(errno, boost::system::system_category());
  }
#endif
  if (!error) acceptor.bind(endpoint, error);
  if (error) throw std::runtime_error(listen_failure(address, port, error));
}

WebServer::WebServer(std::string address, unsigned short port, std::filesystem::path web_root,
                     AsyncApiHandler api, std::vector<std::string> allowed_origins, std::string write_token,
                     std::vector<std::string> allowed_hosts, std::vector<NamedToken> tokens, bool require_token,
                     std::shared_ptr<Sandboxes> sandboxes, std::string client_ip_header, std::shared_ptr<TokenFile> token_file,
                     std::chrono::steady_clock::duration read_timeout)
    : impl_(std::make_unique<Impl>()) {
  impl_->shared.web_root = std::move(web_root);
  impl_->shared.api = std::move(api);
  impl_->shared.read_timeout = read_timeout;
  for (const auto& origin : allowed_origins) {
    if (!normalize_origin(origin)) throw std::invalid_argument("invalid allowed origin: " + origin);
  }
  for (const auto& host : allowed_hosts) {
    if (host_name(host).empty()) throw std::invalid_argument("invalid allowed host: " + host);
  }
  impl_->shared.allowed_hosts = std::move(allowed_hosts);
  impl_->shared.write_policy = {address, std::move(write_token), allowed_origins, std::move(tokens), require_token, std::move(sandboxes), std::move(client_ip_header), std::move(token_file)};
  impl_->shared.allowed_origins = std::move(allowed_origins);
  impl_->address = std::move(address);
  impl_->requested_port = port;
}

WebServer::~WebServer() { stop(); }

void WebServer::start(int threads) {
  if (impl_->started)
    throw std::logic_error("WebServer::start may be called only once; construct a new WebServer");
  impl_->started = true;
  const tcp::endpoint endpoint{listen_address(impl_->address), impl_->requested_port};
  impl_->work.emplace(impl_->io.get_executor());
  try {
    impl_->listener = std::make_shared<Listener>(impl_->io, endpoint, impl_->shared);
  } catch (const boost::system::system_error& error) {
    impl_->work.reset();
    throw std::runtime_error(listen_failure(impl_->address, impl_->requested_port, error.code()));
  }
  impl_->listener->accept();
  try {
    for (int i = 0; i < std::max(1, threads); ++i) {
      impl_->threads.emplace_back([this] { impl_->io.run(); });
    }
  } catch (...) {
    stop();
    throw;
  }
}

void WebServer::stop() {
  if (!impl_->listener) return;
  auto closed = impl_->listener->close();
  // A failed first thread launch still needs to execute the listener close.
  if (impl_->threads.empty()) {
    while (closed.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      impl_->io.poll_one();
  }
  closed.get();
  impl_->shared.sessions.stop(impl_->threads.empty() ? &impl_->io : nullptr);
  // Let cancellation completions release sessions before the I/O threads exit.
  impl_->work.reset();
  if (impl_->threads.empty()) impl_->io.run();
  for (std::thread& thread : impl_->threads) thread.join();
  impl_->threads.clear();
  {
    // From here no completion posts to a session: the io_context runs no more work.
    const std::lock_guard lock(impl_->shared.life->mutex);
    impl_->shared.life->alive = false;
  }
  impl_->io.stop();
  impl_->listener.reset();
}

void WebServer::broadcast(std::string message) {
  // One update serves every reader, so it shows paths only where all of them may see them.
  if (!open_writes(impl_->shared.write_policy)) message = impl_->shared.without_directories(std::move(message));
  impl_->shared.hub.broadcast(std::make_shared<const std::string>(std::move(message)));
}
void WebServer::set_signal_secrets(std::shared_ptr<SignalSecrets> secrets) {
  if (impl_->started) throw std::logic_error("Attach signal secrets before starting the server");
  if (secrets) impl_->shared.signals = std::move(secrets);
}
void WebServer::set_event_stream(std::shared_ptr<Notifications> events) {
  if (impl_->started) throw std::logic_error("Attach event stream before starting the server");
  impl_->shared.events = std::move(events);
}

void WebServer::set_private_directories(const std::vector<std::filesystem::path>& directories) {
  auto& listed = impl_->shared.private_directories;
  for (const auto& directory : directories) {
    if (directory.empty()) continue;
    std::error_code ec;
    for (const auto& path : {directory, std::filesystem::absolute(directory, ec).lexically_normal()}) {
      auto text = nlohmann::json(path.string()).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
      text = text.substr(1, text.size() - 2);
      if (!text.ends_with('/')) text += '/';
      if (path.is_absolute() && text.size() > 1 && std::find(listed.begin(), listed.end(), text) == listed.end()) listed.push_back(text);
    }
  }
  std::sort(listed.begin(), listed.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
}
void WebServer::set_http_session_limit(std::size_t limit) { impl_->shared.http_session_max = limit; }
void WebServer::set_http_header_timeout(std::chrono::steady_clock::duration timeout) { impl_->shared.header_timeout = timeout; }
void WebServer::set_websocket_session_limit(std::size_t limit) { impl_->shared.slots.set_limit(limit); }

unsigned short WebServer::port() const noexcept {
  return impl_->listener ? impl_->listener->port() : impl_->requested_port;
}

}  // namespace openport::server
