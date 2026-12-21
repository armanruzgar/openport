// openportd: runs one market-data provider, the analytics engine and the web
// terminal's HTTP/WebSocket server.
//
//   openportd                                   # Cboe delayed SPX, SPY, QQQ, IWM and DIA, no key needed
//   openportd --provider databento --symbols SPX,QQQ
//   openportd --provider massive --symbols SPY --poll-seconds 5
//
// API keys come from the environment (DATABENTO_API_KEY, MASSIVE_API_KEY) and never
// leave this machine except to authenticate with that provider.

#include <algorithm>
#include <cstring>
#include <cerrno>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <unistd.h>

#include "openport/analytics/volatility_history.hpp"
#include "openport/md/files.hpp"
#include "openport/providers/cboe.hpp"
#include "openport/providers/demo_feed.hpp"
#include "openport/providers/factory.hpp"
#include "openport/providers/history.hpp"
#include "openport/providers/massive.hpp"
#include "openport/providers/demo.hpp"
#include "openport/providers/options.hpp"
#include "openport/providers/replay.hpp"
#include "openport/server/api.hpp"
#include "openport/server/backtest.hpp"
#include "openport/server/engine.hpp"
#include "openport/server/plans.hpp"
#include "openport/server/replay_host.hpp"
#include "openport/server/run.hpp"
#include "openport/server/web_server.hpp"
#include "openport/server/sandboxes.hpp"
#include "openport/server/web_policy.hpp"
#include "openport/trading/journal.hpp"
#include "openport/server/analysis.hpp"
#include "openport/server/earnings.hpp"
#include "openport/server/event_calendar.hpp"
#include "startup.hpp"

namespace {

using namespace openport;

struct Settings {
  md::ProviderConfig provider{"cboe", "", {}};
  md::ProviderConfig fallback{"", "", {}};
  std::optional<int> fallback_seconds;
  bool explicit_symbols = false;
  md::Subscription subscription{{"SPX", "SPY", "QQQ", "IWM", "DIA"}, 0, 0.0};
  std::string address = "127.0.0.1";
  unsigned short port = 8080;
  bool open = false;
  bool print_url = false;
  bool token_link = true;
  std::filesystem::path crash_log;
  std::filesystem::path web_root;
  std::filesystem::path scenario_dir;
  unsigned backtest_keep = 20;
  std::uint64_t backtest_keep_bytes = 20'000'000'000;
  std::filesystem::path record_file;
  std::filesystem::path record_dir;
  unsigned record_keep_days = 0;
  std::uint64_t record_max_bytes = 0;
  std::optional<std::filesystem::path> candle_dir;
  bool history = true;
  bool series = true;
  bool force = false;
  std::optional<std::filesystem::path> series_dir;
  std::vector<std::filesystem::path> backfill_series;
  bool cboe_holidays = true;
  bool paper_enabled = true;
  bool compact_journals = false;
  bool repair_journals = false;
  bool repair_dry_run = false;
  std::filesystem::path repair_file;
  std::filesystem::path paper_journal;
  trading::SessionConfig paper;
  std::vector<trading::Dividend> dividends;
  std::vector<trading::PlanEvent> event_calendar;
  bool massive_dividends = false;
  bool dividends_source = false;
  bool cboe_soq = false;
  std::vector<trading::CorporateAction> corporate_actions;
  std::vector<analytics::EventLabel> events;
  const server::PlanPreset* plan = server::find_plan("practice");
  std::optional<trading::Money> paper_cash;
  std::string paper_fill_model = "as_displayed";
  std::optional<int> paper_slippage_ticks, paper_fill_latency_ms, paper_impact_ticks;
  int paper_queue_seed = 0, paper_stop_stress_ticks = 0, paper_stop_stress_percent = 200;
  std::string write_token;
  std::filesystem::path write_token_file;
  std::filesystem::path notify_config;
  std::vector<server::NamedToken> tokens;
  std::filesystem::path token_file;
  bool require_token = false;
  server::Sandboxes::Options sandboxes;
  std::string client_ip_header;
  int threads = 2;
  double rate = 0.04;
  pricing::AmericanModel american_model = pricing::AmericanModel::LeisenReimer;
  std::vector<std::string> allowed_origins;
  std::vector<std::string> allowed_hosts;
  /// The flags given that seed only a new main journal (plan, cash, fee, fills), as typed.
  std::vector<std::pair<std::string, std::string>> seed_flags;
};

/// Without an error this is --help's answer: it goes to stdout and exits 0. With one,
/// only the reason and a pointer to --help go to stderr, with status 2, so the reason
/// does not scroll away above the whole usage text.
int usage(const char* error = nullptr) {
  if (error) {
    std::fprintf(stderr, "openportd: %s\nRun openportd --help for usage.\n", error);
    return 2;
  }
  auto* out = stdout;
  std::fprintf(
      out,
      "usage: openportd [--provider NAME] [--symbols SPX,SPY,QQQ,IWM,DIA] [--address ADDR] [--port N]\n"
      "                 [--scenario-dir DIR] [--web-root DIR] [--expiries N] [--window F] [--poll-seconds N]\n"
      "                 [--record-keep-days N] [--record-max-gb X]\n"
      "                 [--record FILE] [--record-dir DIR] [--rate R] [--american-model lr|bs2002|baw]\n"
      "                 [--option KEY=VALUE]... [--allowed-origin ORIGIN]...\n"
      "                 [--fallback-provider NAME [--fallback-seconds N] [--fallback-option KEY=VALUE]...]\n"
      "                 [--allowed-host NAME]... [--token-file FILE] [--require-token]\n"
      "                 [--notify-config FILE] [--backtest-keep N] (default 20, 0 unlimited)\n"
      "                 [--backtest-keep-gb X] (default 20, 0 unlimited)\n"
      "                 [--paper-journal PATH] [--plan ID] [--paper-cash DECIMAL] [--paper-fee DECIMAL]\n"
      "                 [--paper-fill-model as_displayed|conservative|midpoint|queue] [--paper-queue-seed N]\n"
      "                 [--paper-slippage-ticks N] [--paper-fill-latency-ms N] [--paper-impact-ticks N]\n"
      "                 [--paper-stop-stress-ticks N] [--paper-stop-stress-percent N]\n"
      "                 [--sandboxes N] [--sandbox-idle-seconds N] [--client-ip-header NAME]\n"
      "                 [--no-paper] [--write-token TOKEN] [--write-token-file PATH] [--candle-dir DIR] [--no-history]\n"
      "                 [--dividends FILE|massive] [--event-calendar FILE] [--events FILE] [--no-cboe-holidays]\n"
      "                 [--am-settlement manual|cboe] [--corporate-actions FILE]\n"
      "                 [--series-dir DIR] [--no-series]\n"
      "                 [--open] [--no-token-link] [--crash-log PATH]\n"
      "       openportd --print-url [--open] [--write-token-file PATH] [--address ADDR] [--port N]\n"
      "       openportd --backfill-series FILE... [--force] [--series-dir DIR]\n"
      "       openportd --verify-run JOURNAL\n"
      "       openportd --backtest PLAYBOOK[@VERSION][,PLAYBOOK[@VERSION]...] --plan PLAN (--days FILE | --recordings DIR | --scenarios N --seed S) --out REPORT.json\n"
      "                 [--playbooks FILE] [--paper-journal PATH] [--scenario-dir DIR] [--workers 1..16]\n"
      "       openportd --import-day databento|thetadata|massive --symbols SPX,SPY\n"
      "                 (--date YYYY-MM-DD | --import-days YYYY-MM-DD..YYYY-MM-DD)...\n"
      "                 [--expiries N] [--window F] [--out DIR] (default ./recordings)\n"
      "       openportd --compact-journals [--paper-journal PATH]\n"
      "       openportd --repair-journals [--dry-run] [--file PATH] [--paper-journal PATH]\n"
      "       openportd --version\n\n"
      "paper: durable paper trading on index, equity and ETF options; cash 100000, fee\n"
      "       0.65; more named accounts live in an accounts directory beside the journal\n"
      "compact: rewrite journals from builds before the compact format, keeping each\n"
      "         original as FILE.bak, then exit; stop openportd first\n"
      "repair: cut a torn last line, as a full disk leaves, off each journal, keeping the\n"
      "        original as FILE.torn-TIME, then exit; stop openportd first\n"
      "        --dry-run reports bytes cut and records kept without changes; --file selects one journal\n"
      "        exit 0: inspected/repaired; 1: a journal failed; 2: invalid options\n"
      "plan: rules for a new journal (presets below); default practice;\n"
      "      --paper-cash sets a practice journal's balance; other presets keep their own\n"
      "fill model: seeds only a new main journal; numeric execution flags override the model\n"
      "            slippage/impact: 0..10 ticks, latency: 0..60000 ms; saved rules win on restart\n"
      "            queue: resting limits wait behind a seeded estimate of the queue at their price\n"
      "            stop stress: 0..10 extra ticks on stops reached in a fast market, off at 0;\n"
      "            fast is a spread or quote rate at --paper-stop-stress-percent (101..1000) of normal\n"
      "write token: --write-token overrides OPENPORT_WRITE_TOKEN; required for remote writes\n"
      "write token file: without either, the token kept in PATH, created at random if missing,\n"
      "                  with a link that saves it in a browser tab printed at startup\n"
      "                  --no-token-link prints the --print-url command instead, for services\n"
      "                  whose stdout goes to a shared log such as journald\n"
      "open: launch the terminal in the default browser after startup (opt-in); creates a\n"
      "      write-token beside the journal unless a token is already configured; the link\n"
      "      is the launcher's argument, which ps shows other local users while it runs\n"
      "print-url: print the link from existing token settings and exit; add --open to open it\n"
      "crash log: local fatal signal record, default crash.log beside the paper journal\n"
      "dividends: SYMBOL,YYYY-MM-DD,AMOUNT lines (ex-date, dollars a share); on each ex-date\n"
      "           held shares receive the dividend and short shares pay it. \"massive\" reads\n"
      "           them for the stock and ETF symbols from Massive's API instead, every six\n"
      "           hours, with MASSIVE_API_KEY (any stocks plan), whatever the provider\n"
      "corporate actions: SYMBOL,YYYY-MM-DD,split,NUMERATOR:DENOMINATOR lines (2:1 doubles\n"
      "                   the shares, 1:10 is a reverse split); on each ex-date held shares\n"
      "                   split and their options take the adjusted deliverable\n"
      "am settlement: \"cboe\" settles live AM index options (SPX, RUT, DJX, VIX) on the\n"
      "               special opening quotation Cboe publishes (SET, RLS, DJS, VRO), fetched\n"
      "               from cdn.cboe.com; default manual (POST /api/settlements), which stays\n"
      "               the fallback; not available with demo or replay providers\n"
      "series: --series-dir DIR (default series beside candle-dir), --no-series\n"
      "        --backfill-series FILE... [--force] rebuilds recording minutes offline and exits\n"
      "events: YYYY-MM-DD,Label lines for volatility session moves; labels are 1-160 bytes\n"
      "earnings: --event-calendar earnings events record the front straddle's implied move\n"
      "          before each and the realized move after, in earnings.json beside the candle\n"
      "          directory (default ~/.openport/earnings.json; memory only for replay/demo)\n"
      "analysis: imported portfolios are kept in analysis/ beside the candle directory\n"
      "          (default ~/.openport/analysis; memory only for replay/demo)\n"
      "rate: assumed flat zero rate in [-0.05, 0.25], default 0.04 (4%%)\n"
      "allowed origins: exact http[s]://host[:port], in addition to same-origin\n"
      "allowed hosts: names the server answers to besides IP addresses, localhost and the\n"
      "               allowed origins' hosts, such as a reverse proxy's upstream name\n"
      "databento: --expiries and --window must be 0 (whole-chain upstream subscription)\n"
      "tradier: --option sandbox=true for delayed data; poll interval follows request budget\n"
      "         option sizes are contracts by default; --option option_size_unit=hundreds|unknown\n"
      "tastytrade: production OAuth only; DXLink times are milliseconds by default;\n"
      "            --option dxlink_time_unit=unknown leaves market times at zero\n"
      "schwab: Trader API OAuth refresh token; poll interval follows the request budget\n"
      "alpaca: equity and ETF options only (no SPX); --option feed=indicative|opra\n"
      "        --option stock_feed=iex|sip|delayed_sip\n"
      "ibkr: local Client Portal gateway you have logged in to; needs --expiries and --window;\n"
      "      --option base_url=https://localhost:5000/v1/api --option max_lines=100\n"
      "fallback: another live provider takes over an underlying once the main one has been\n"
      "          in error or silent for N seconds (default 30), and hands it back once it\n"
      "          has been fresh for as long; its data reports delayed and fills name the feed\n"
      "          that priced them\n"
      "record: create a new compressed event file (existing files are never overwritten);\n"
      "        --record-dir rolls at each trading-date boundary; retention defaults off\n"
      "        --record-keep-days N (calendar days), --record-max-gb X (decimal GB); the\n"
      "        web terminal replays recordings from it (default ~/.openport/recordings)\n"
      "charts: one-minute bars persist in --candle-dir (default ~/.openport/candles; replay/demo\n"
      "        keeps them in memory); Cboe's free delayed chart history backfills them\n"
      "        unless --no-history (always off for replay/demo)\n"
      "holidays: Cboe's published holiday schedule is read daily, so a closure it announces\n"
      "          applies without a new build, unless --no-cboe-holidays (always off for replay/demo)\n"
      "replay: --option file=PATH [--option speed=1|10|60|max] [--option loop=on|off]\n"
      "demo: simulated regular sessions, rotating forever; --option days=ID,ID,...\n"
      "      --option speed=1|2|5|10|30|60|120|300 (default 1); no network services\n"
      "      --option revision=1..%d (default %d); older revisions keep prior symbols, calendar, timing, volume and quotes\n"
      "      symbols default to the selected days; journal defaults to ~/.openport/demo/paper-journal.jsonl\n"
      "providers:",
      // From the generator's own constant, so a new revision cannot leave the help behind.
      providers::kScenarioRevision, providers::kScenarioRevision);
  for (auto name : providers::provider_names()) {
    std::fprintf(out, " %.*s", static_cast<int>(name.size()), name.data());
  }
  std::fprintf(out,
               "\nkeys are read from the environment: DATABENTO_API_KEY, MASSIVE_API_KEY,\n"
               "TRADIER_ACCESS_TOKEN, TASTYTRADE_CLIENT_SECRET, TASTYTRADE_REFRESH_TOKEN,\n"
               "optionally TASTYTRADE_CLIENT_ID, SCHWAB_CLIENT_ID, SCHWAB_CLIENT_SECRET,\n"
               "SCHWAB_REFRESH_TOKEN, APCA_API_KEY_ID and APCA_API_SECRET_KEY. No broker\n"
               "credential flags.\n");
  std::fprintf(out, "\nplan presets (--plan seeds any of them in a new journal; over HTTP, steps marked 'after X' need a pass of X first):\n");
  for (const auto& plan : server::plan_presets()) {
    std::fprintf(out, "  %s", plan.id.c_str());
    if (!plan.unlocked_by.empty()) std::fprintf(out, " (after %s)", plan.unlocked_by.c_str());
    std::fprintf(out, "\n");
  }
  return 0;
}

std::vector<std::string> split(const std::string& list) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= list.size()) {
    const std::size_t comma = list.find(',', start);
    std::string item = list.substr(start, comma - start);
    for (char& c : item) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (!item.empty()) out.push_back(item);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return out;
}

std::string env_key_for(std::string name) {
  for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  const char* value = std::getenv((name + "_API_KEY").c_str());
  return value ? value : "";
}

/// The built web terminal: $OPENPORT_WEB_ROOT, beside the running binary, or ./web/dist.
std::filesystem::path find_web_root(const char* argv0) {
  if (const char* env = std::getenv("OPENPORT_WEB_ROOT")) return env;
  std::error_code ec;
  const auto working = std::filesystem::current_path(ec);
  return startup::web_root_beside(startup::executable_path(argv0), working);
}

std::string size_text(std::uintmax_t bytes) {
  char text[32];
  if (bytes >= 1'000'000) std::snprintf(text, sizeof text, "%.1f MB", static_cast<double>(bytes) / 1e6);
  else std::snprintf(text, sizeof text, "%.1f KB", static_cast<double>(bytes) / 1e3);
  return text;
}

int compact_journals(const std::filesystem::path& journal, const std::filesystem::path& accounts) {
  const auto results = server::compact_paper_journals(journal, accounts);
  if (results.empty()) std::printf("no paper journals at %s\n", journal.c_str());
  bool failed = false;
  for (const auto& r : results) {
    if (!r.error.empty()) {
      failed = true;
      std::fprintf(stderr, "%s: left as it was: %s\n", r.file.c_str(), r.error.c_str());
    } else if (r.backup.empty()) {
      std::printf("%s: already compact (%s)\n", r.file.c_str(), size_text(r.bytes_before).c_str());
    } else {
      std::printf("%s: %s -> %s; the original is %s\n", r.file.c_str(), size_text(r.bytes_before).c_str(),
                  size_text(r.bytes_after).c_str(), r.backup.filename().c_str());
    }
  }
  return failed ? 1 : 0;
}

/// --repair-journals: cuts torn last lines off the main journal and the accounts' ones.
int repair_journals(const std::filesystem::path& journal, const std::filesystem::path& accounts,
                    bool dry_run, const std::filesystem::path& single) {
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  if (!single.empty()) files = {single};
  else {
    if (std::filesystem::is_regular_file(journal, ec)) files.push_back(journal);
    std::vector<std::filesystem::path> named;
    for (const auto& directory : {accounts, std::filesystem::absolute(journal).parent_path() / "replays"}) {
      if (!std::filesystem::is_directory(directory, ec)) continue;
      for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
        if (entry.path().extension() == ".jsonl") named.push_back(entry.path());
    }
    std::sort(named.begin(), named.end());
    files.insert(files.end(), named.begin(), named.end());
  }
  if (files.empty()) std::printf("no paper journals at %s\n", journal.c_str());
  bool failed = false;
  for (const auto& file : files) {
    try {
      const auto repaired = trading::FileJournal::repair(file.string(), dry_run);
      if (dry_run) {
        std::printf("%s: would cut %zu bytes; %zu records kept\n", file.c_str(), repaired.bytes_cut, repaired.records_kept);
        continue;
      }
      // An empty journal held no transaction: its account starts afresh.
      if (repaired.bytes_cut == 0) {
        std::printf("%s: %s\n", file.c_str(), repaired.empty ? "empty, holds no transaction" : "whole");
      } else {
        std::printf("%s: cut a torn last line (%zu bytes)%s; the original is %s\n", file.c_str(),
                    repaired.bytes_cut, repaired.empty ? ", leaving no transaction" : "",
                    std::filesystem::path(repaired.backup).filename().c_str());
      }
    } catch (const std::exception& error) {
      failed = true;
      std::fprintf(stderr, "%s: left as it was: %s\n", file.c_str(), error.what());
    }
  }
  return failed ? 1 : 0;
}

/// The write token kept in `path`: read when present, else created at random with
/// owner-only permissions, so a container keeps its token in its volume. A file that
/// exists but cannot be read is an error, never a reason to replace the token that
/// saved links and scripts use; one that holds a token must be its owner's alone.
std::string load_write_token(const std::filesystem::path& path, bool create = true) {
  const auto read = [&] {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
      if (errno == ENOENT) return std::string{};
      if (errno == ELOOP) throw std::runtime_error(path.string() + " is a symlink; name the token file itself");
      throw std::runtime_error("cannot read " + path.string() + ": " + std::strerror(errno) +
                               "; it keeps its token: fix its permissions, or remove it to make a new one");
    }
    struct Close { int fd; ~Close() { ::close(fd); } } close_on_return{fd};
    struct stat info {};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) throw std::runtime_error(path.string() + " is not a regular file");
    std::string text;
    char buffer[512];
    while (text.size() < 4096) {
      const auto count = ::read(fd, buffer, sizeof buffer);
      if (count < 0) throw std::runtime_error("cannot read " + path.string() + ": " + std::strerror(errno));
      if (count == 0) break;
      text.append(buffer, static_cast<std::size_t>(count));
    }
    std::string token = text.substr(0, text.find('\n'));
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.pop_back();
    // Root may read the service user's file (sudo openportd --print-url ...).
    if (!token.empty() && ((info.st_mode & 077) != 0 || (info.st_uid != ::geteuid() && ::geteuid() != 0)))
      throw std::runtime_error(path.string() + " holds the write token, so only its owner may read it (chmod 600)");
    return token;
  };
  if (auto token = read(); !token.empty()) return token;
  if (!create) throw std::runtime_error("no token in " + path.string() + "; start openportd with --open or --write-token-file first");
  std::array<unsigned char, 16> bytes{};
  if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
    throw std::runtime_error("cannot generate a write token");
  std::string token;
  for (const unsigned char b : bytes) {
    constexpr char kHex[] = "0123456789abcdef";
    token += kHex[b >> 4];
    token += kHex[b & 15];
  }
  if (path.has_parent_path()) md::create_private_directories(path.parent_path());
  // Written in full beside the file and then put in place, so a failed write never
  // leaves an empty token file behind. An empty one (touched, or emptied to rotate
  // the token) is replaced; a missing one is created only if no other start won.
  const auto temporary = path.string() + ".tmp." + std::to_string(::getpid());
  const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) throw std::runtime_error("cannot create " + temporary + ": " + std::strerror(errno));
  const std::string line = token + "\n";
  const bool written = ::write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size()) && ::fsync(fd) == 0;
  ::close(fd);
  if (!written) { ::unlink(temporary.c_str()); throw std::runtime_error("cannot write " + path.string()); }
  std::error_code ec;
  const bool replace = std::filesystem::exists(path, ec);
  const int placed = replace ? std::rename(temporary.c_str(), path.c_str()) : ::link(temporary.c_str(), path.c_str());
  const int error = errno;
  ::unlink(temporary.c_str());
  if (placed != 0) {
    if (error == EEXIST) if (auto existing = read(); !existing.empty()) return existing;
    throw std::runtime_error("cannot create " + path.string() + ": " + std::strerror(error));
  }
  return token;
}

}  // namespace

int import_command(int argc, char** argv) {
  using namespace openport;
  providers::ImportDay request;
  std::vector<std::string> dates;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (i + 1 == argc) return usage("missing value for import option");
    const std::string value = argv[++i];
    if (arg == "--import-day") request.provider = value;
    else if (arg == "--date" || arg == "--import-days") dates.push_back(value);
    else if (arg == "--symbols") request.subscription.underlyings = split(value);
    else if (arg == "--expiries") request.subscription.max_expiries = providers::parse_integer(value, "--expiries");
    else if (arg == "--window") request.subscription.strike_window = providers::parse_fraction(value, "--window");
    else if (arg == "--out") request.output = value;
    else return usage("unknown import option");
  }
  const auto selected = providers::import_dates(dates);
  const auto today = md::new_york_time(md::now()).date;
  // Databento and Massive need a key for a day they are asked for, once every date has
  // been checked (closed and already imported days ask for nothing). A missing key is
  // not a usage error: it is said alone, with status 1, before any progress.
  const char* key_variable = request.provider == "databento" ? "DATABENTO_API_KEY"
                           : request.provider == "massive" ? "MASSIVE_API_KEY" : nullptr;
  bool keyless = false;
  const auto history_source = [&] {
    if (key_variable) {
      const char* key = std::getenv(key_variable);
      if (!key || !*key) {
        keyless = true;
        throw std::runtime_error(std::string("import: set ") + key_variable);
      }
    }
    return providers::make_history_source(request.provider);
  };
  // Announced with the first progress line. A day's first "importing" report comes
  // before its source exists, so it is left out: the windows follow once it does.
  bool announced = false;
  try {
    providers::import_days(request, selected, today, history_source,
        [&](const providers::ImportDayProgress& update) {
          if (update.state == "importing" && update.total_windows == 0) return;
          if (!announced) {
            std::fprintf(stderr, "Importing %s; data stays in %s\n", request.provider.c_str(), request.output.c_str());
            announced = true;
          }
          if (update.state != "importing" || update.windows <= 1 || update.windows % 20 == 0 || update.windows == update.total_windows)
            std::fprintf(stderr, "import: day %zu/%zu %s %s; %zu/%zu windows, %llu events\n",
                update.day, update.days, md::format_date(update.date).c_str(), update.state.c_str(),
                update.windows, update.total_windows, static_cast<unsigned long long>(update.events));
        });
    return 0;
  } catch (const std::invalid_argument& error) {
    return usage(error.what());
  } catch (const std::exception& error) {
    if (keyless) std::fprintf(stderr, "openportd: import: set %s to import from %s\n", key_variable, request.provider.c_str());
    else std::fprintf(stderr, "openportd: %s\n", error.what());
    return 1;
  }
}

int run(int argc, char** argv) {
  Settings settings;
  settings.web_root = find_web_root(argv[0]);
  if (const auto* token = std::getenv("OPENPORT_WRITE_TOKEN")) settings.write_token = token;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--help" || arg == "-h") return usage();
    if (arg == "--version") { std::printf("openportd %s\n", OPENPORT_VERSION); return 0; }
    if (arg == "--open") { settings.open = true; continue; }
    if (arg == "--print-url") { settings.print_url = true; continue; }
    if (arg == "--no-token-link") { settings.token_link = false; continue; }
    if (arg == "--require-token") { settings.require_token = true; continue; }
    if (arg == "--no-paper") { settings.paper_enabled = false; continue; }
    if (arg == "--no-series") { settings.series = false; continue; }
    if (arg == "--force") { settings.force = true; continue; }
    if (arg == "--backfill-series") {
      const auto before = settings.backfill_series.size();
      while (i + 1 < argc && !std::string_view(argv[i + 1]).starts_with("--"))
        settings.backfill_series.emplace_back(argv[++i]);
      if (settings.backfill_series.size() == before) return usage("--backfill-series requires recording files");
      continue;
    }
    if (arg == "--no-history") { settings.history = false; continue; }
    if (arg == "--no-cboe-holidays") { settings.cboe_holidays = false; continue; }
    if (arg == "--compact-journals") { settings.compact_journals = true; continue; }
    if (arg == "--dry-run") { settings.repair_dry_run = true; continue; }
    if (arg == "--repair-journals") { settings.repair_journals = true; continue; }
    if (!has_value) return usage(("missing value for " + arg).c_str());
    const std::string value = argv[++i];
    if (arg == "--crash-log") {
      if (value.empty()) return usage("--crash-log requires a nonempty path");
      settings.crash_log = value;
    } else if (arg == "--file") { settings.repair_file = value; }
    else if (arg == "--provider") {
      settings.provider.name = value;
    } else if (arg == "--sandboxes") {
      settings.sandboxes.capacity = static_cast<std::size_t>(providers::parse_integer(value, "--sandboxes"));
    } else if (arg == "--sandbox-idle-seconds") {
      settings.sandboxes.idle = std::chrono::seconds(providers::parse_integer(value, "--sandbox-idle-seconds", 1));
    } else if (arg == "--client-ip-header") {
      if (value.empty() || !std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
          })) return usage("--client-ip-header takes a header name");
      settings.client_ip_header = value;
    } else if (arg == "--symbols") {
      settings.subscription.underlyings = split(value);
      settings.explicit_symbols = true;
    } else if (arg == "--address") {
      settings.address = value;
    } else if (arg == "--port") {
      settings.port =
          static_cast<unsigned short>(providers::parse_integer(value, "--port", 1, 65535));
    } else if (arg == "--allowed-origin") {
      // As the web server will check it, before anything is created or started.
      if (!server::normalize_origin(value))
        return usage(("invalid allowed origin " + value + ": --allowed-origin takes http[s]://host[:port]").c_str());
      settings.allowed_origins.push_back(value);
    } else if (arg == "--allowed-host") {
      if (!server::host_allowed(value, {}, {value})) return usage("--allowed-host takes a host name");
      settings.allowed_hosts.push_back(value);
    } else if (arg == "--paper-journal") {
      if (value.empty()) return usage("--paper-journal requires a nonempty path");
      settings.paper_journal = value;
    } else if (arg == "--plan") {
      const auto* plan = server::find_plan(value);
      if (!plan) return usage("--plan must be practice or an evaluation or funded plan ID (see --help)");
      settings.plan = plan;
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-cash") {
      settings.paper_cash = trading::Money::parse(value);
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-fee") {
      settings.paper.fee_per_contract = trading::Money::parse(value);
      if (settings.paper.fee_per_contract < trading::Money{}) return usage("--paper-fee must be nonnegative");
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-fill-model") {
      if (value != "as_displayed" && value != "conservative" && value != "midpoint" && value != "queue")
        return usage("--paper-fill-model must be as_displayed, conservative, midpoint or queue");
      settings.paper_fill_model = value;
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-slippage-ticks") {
      settings.paper_slippage_ticks = providers::parse_integer(value, "--paper-slippage-ticks", 0, 10);
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-fill-latency-ms") {
      settings.paper_fill_latency_ms = providers::parse_integer(value, "--paper-fill-latency-ms", 0, 60000);
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-impact-ticks") {
      settings.paper_impact_ticks = providers::parse_integer(value, "--paper-impact-ticks", 0, 10);
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-queue-seed") {
      settings.paper_queue_seed = providers::parse_integer(value, "--paper-queue-seed", 0, 2147483647);
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-stop-stress-ticks") {
      settings.paper_stop_stress_ticks = providers::parse_integer(value, "--paper-stop-stress-ticks", 0, 10);
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--paper-stop-stress-percent") {
      settings.paper_stop_stress_percent = providers::parse_integer(value, "--paper-stop-stress-percent", 101, 1000);
      settings.seed_flags.emplace_back(arg, value);
    } else if (arg == "--write-token") {
      if (value.empty()) return usage("--write-token requires a nonempty token");
      settings.write_token = value;
    } else if (arg == "--notify-config") {
      if (value.empty()) return usage("--notify-config requires a nonempty path");
      settings.notify_config = value;
    } else if (arg == "--token-file") {
      settings.token_file = value;
      std::ifstream input(value);
      if (!input) return usage("Cannot read token file");
      settings.tokens = server::parse_token_file(std::string(std::istreambuf_iterator<char>(input), {}));
    } else if (arg == "--write-token-file") {
      if (value.empty()) return usage("--write-token-file requires a nonempty path");
      settings.write_token_file = value;
    } else if (arg == "--record") {
      if (value.empty()) return usage("--record requires a nonempty path");
      settings.record_file = value;
    } else if (arg == "--record-dir") {
      if (value.empty()) return usage("--record-dir requires a nonempty path");
      settings.record_dir = value;
    } else if (arg == "--record-keep-days") {
      settings.record_keep_days = providers::parse_integer(value, "--record-keep-days", 0, 36500);
    } else if (arg == "--record-max-gb") {
      double gb = 0;
      std::istringstream input(value);
      input.imbue(std::locale::classic());
      input >> std::noskipws >> gb;
      if (!input || input.peek() != std::char_traits<char>::eof() || !std::isfinite(gb) || gb < 0 || gb > 1'000'000)
        return usage("--record-max-gb must be a finite number in [0, 1000000]");
      settings.record_max_bytes = static_cast<std::uint64_t>(gb * 1'000'000'000);
      if (gb > 0 && settings.record_max_bytes == 0) return usage("--record-max-gb must be at least one byte");
    } else if (arg == "--series-dir") {
      if (value.empty()) return usage("--series-dir requires a nonempty path");
      settings.series_dir = value;
    } else if (arg == "--candle-dir") {
      if (value.empty()) return usage("--candle-dir requires a nonempty path");
      settings.candle_dir = value;
    } else if (arg == "--events") {
      std::ifstream file(value);
      if (!file) return usage(("--events: cannot read " + value).c_str());
      try { settings.events = analytics::parse_events(file); }
      catch (const std::exception& e) { return usage(("--events " + value + ": " + e.what()).c_str()); }
    } else if (arg == "--event-calendar") {
      std::ifstream file(value);
      if (!file) return usage(("--event-calendar: cannot read " + value).c_str());
      try { settings.event_calendar = trading::parse_event_calendar(file); }
      catch (const std::exception& error) { return usage(("--event-calendar " + value + ": " + error.what()).c_str()); }
    } else if (arg == "--corporate-actions") {
      std::ifstream file(value);
      if (!file) return usage(("--corporate-actions: cannot read " + value).c_str());
      try {
        settings.corporate_actions = trading::parse_corporate_actions(file);
      } catch (const std::invalid_argument& error) {
        return usage(error.what());
      }
    } else if (arg == "--am-settlement") {
      if (value != "manual" && value != "cboe") return usage("--am-settlement must be manual or cboe");
      settings.cboe_soq = value == "cboe";
    } else if (arg == "--dividends" && value == "massive") {
      settings.massive_dividends = true;
      settings.dividends_source = true;
    } else if (arg == "--dividends") {
      settings.dividends_source = true;
      std::ifstream file(value);
      if (!file) return usage(("--dividends: cannot read " + value).c_str());
      try {
        settings.dividends = trading::parse_dividends(file);
      } catch (const std::invalid_argument& error) {
        return usage(error.what());
      }
    } else if (arg == "--backtest-keep") {
      settings.backtest_keep = providers::parse_integer(value, "--backtest-keep");
    } else if (arg == "--backtest-keep-gb") {
      double gb = 0;
      std::istringstream input(value);
      input.imbue(std::locale::classic());
      input >> std::noskipws >> gb;
      if (!input || input.peek() != std::char_traits<char>::eof() || !std::isfinite(gb) || gb < 0 || gb > 1'000'000)
        return usage("--backtest-keep-gb must be a finite number in [0, 1000000]");
      settings.backtest_keep_bytes = static_cast<std::uint64_t>(gb * 1'000'000'000);
      if (gb > 0 && settings.backtest_keep_bytes == 0) return usage("--backtest-keep-gb must be at least one byte");
    } else if (arg == "--scenario-dir") {
      settings.scenario_dir = value;
    } else if (arg == "--web-root") {
      settings.web_root = value;
    } else if (arg == "--expiries") {
      settings.subscription.max_expiries = providers::parse_integer(value, "--expiries");
    } else if (arg == "--window") {
      settings.subscription.strike_window = providers::parse_fraction(value, "--window");
    } else if (arg == "--rate") {
      std::istringstream input(value);
      input.imbue(std::locale::classic());
      input >> std::noskipws >> settings.rate;
      if (!input || input.peek() != std::char_traits<char>::eof() ||
          !std::isfinite(settings.rate) || settings.rate < -0.05 || settings.rate > 0.25)
        return usage("--rate must be a finite number in [-0.05, 0.25]");
    } else if (arg == "--american-model") {
      const auto model = pricing::parse_american_model(value);
      if (!model) return usage("--american-model must be lr, bs2002 or baw");
      settings.american_model = *model;
    } else if (arg == "--poll-seconds") {
      settings.provider.options["poll_seconds"] = value;
    } else if (arg == "--fallback-provider") {
      settings.fallback.name = value;
    } else if (arg == "--fallback-seconds") {
      settings.fallback_seconds = providers::parse_integer(value, "--fallback-seconds", 1, 3600);
    } else if (arg == "--fallback-option") {
      const std::size_t eq = value.find('=');
      if (eq == std::string::npos) return usage("--fallback-option takes KEY=VALUE");
      settings.fallback.options[value.substr(0, eq)] = value.substr(eq + 1);
    } else if (arg == "--option") {
      const std::size_t eq = value.find('=');
      if (eq == std::string::npos) return usage("--option takes KEY=VALUE");
      settings.provider.options[value.substr(0, eq)] = value.substr(eq + 1);
    } else {
      return usage(("unknown option " + arg).c_str());
    }
  }
  const bool demo = settings.provider.name == providers::kDemoProvider;
  if (settings.sandboxes.capacity && !demo) return usage("--sandboxes requires --provider demo");
  if (settings.sandboxes.capacity && !settings.paper_enabled) return usage("--sandboxes requires paper trading");
  const bool offline = demo || settings.provider.name == "replay";
  if (settings.fallback.name.empty() && (settings.fallback_seconds || !settings.fallback.options.empty()))
    return usage("--fallback-seconds and --fallback-option require --fallback-provider");
  if (!settings.fallback.name.empty() && offline) return usage("--fallback-provider needs a live --provider");
  if (settings.paper_journal.empty()) {
    if (const auto* home = std::getenv("HOME"))
      settings.paper_journal = std::filesystem::path(home) /
          (demo ? ".openport/demo/paper-journal.jsonl" : ".openport/paper-journal.jsonl");
  }
  // Everything kept beside the journal (market halts, playbooks, sandboxes, replays,
  // backtests) is named from its directory, which a bare file name leaves empty.
  if (!settings.paper_journal.empty()) {
    std::error_code absolute_error;
    if (auto full_journal = std::filesystem::absolute(settings.paper_journal, absolute_error); !absolute_error)
      settings.paper_journal = std::move(full_journal);
  }
  if (demo && settings.massive_dividends) return usage("demo: --dividends massive needs network access; use a file");
  if (offline && settings.cboe_soq) return usage("--am-settlement cboe is for live providers; demo and replay settle AM on the opening print");
  if (settings.open || settings.print_url) {
    if (settings.compact_journals || settings.repair_journals || settings.repair_dry_run ||
        !settings.repair_file.empty() || settings.force || !settings.backfill_series.empty())
      return usage("--open and --print-url cannot be combined with maintenance commands");
    if (settings.write_token.empty() && settings.write_token_file.empty() && settings.token_file.empty()) {
      if (settings.paper_journal.empty()) return usage("specify --write-token-file when HOME is unavailable");
      settings.write_token_file = settings.paper_journal.parent_path() / "write-token";
    }
  }
  if (settings.print_url) {
    if (settings.write_token.empty() && settings.write_token_file.empty())
      return usage("named tokens are not selected automatically; specify --write-token-file for a legacy token");
    if (settings.write_token.empty()) settings.write_token = load_write_token(settings.write_token_file, false);
    const auto url = startup::terminal_url(settings.address, settings.port, settings.write_token);
    std::printf("%s\n", url.c_str());
    std::fflush(stdout);
    if (settings.open && !startup::open_browser(url)) {
      std::fprintf(stderr, "openportd: cannot open browser; open the printed link manually\n");
      return 1;
    }
    return 0;
  }
  std::filesystem::path candle_directory;
  if (settings.candle_dir) candle_directory = *settings.candle_dir;
  else if (const auto* home = std::getenv("HOME")) candle_directory = std::filesystem::path(home) / ".openport/candles";
  const auto series_directory = settings.series_dir.value_or(candle_directory.empty()
      ? std::filesystem::path{} : std::filesystem::absolute(candle_directory).parent_path() / "series");
  if (settings.force && settings.backfill_series.empty()) return usage("--force requires --backfill-series");
  if (!settings.backfill_series.empty()) {
    if (!settings.series) return usage("--backfill-series conflicts with --no-series");
    if (series_directory.empty()) return usage("specify --series-dir when HOME is unavailable");
    // Reject any simulated input before writing any of a multi-file invocation.
    for (const auto& file : settings.backfill_series) {
      md::RecordingReader reader(file);
      if (server::simulated_series_recording(reader.header().provider)) return usage("demo recordings are simulated and cannot be backfilled");
    }
    server::SeriesStore store(series_directory);
    analytics::AnalyticsOptions options;
    options.fallback_rate = settings.rate;
    options.american_model = settings.american_model;
    std::size_t written = 0;
    for (const auto& file : settings.backfill_series)
      written += server::backfill_series(file, store, settings.force, options);
    const auto state = store.status(0);
    if (!state.last_error.empty()) { std::fprintf(stderr, "%s\n", state.last_error.c_str()); return 1; }
    std::printf("series: %zu minutes written to %s\n", written, series_directory.c_str());
    return 0;
  }
  // More named accounts live beside the main journal, one journal each.
  const auto paper_accounts = settings.paper_journal.empty()
      ? std::filesystem::path{} : std::filesystem::absolute(settings.paper_journal).parent_path() / "accounts";
  // Checked before compacting, which rewrites every journal: it has no dry run.
  if ((settings.repair_dry_run || !settings.repair_file.empty()) && !settings.repair_journals)
    throw std::invalid_argument("--dry-run and --file require --repair-journals");
  if (settings.compact_journals && settings.repair_journals)
    throw std::invalid_argument("--compact-journals and --repair-journals are separate runs");
  if (settings.compact_journals) {
    if (settings.paper_journal.empty()) return usage("HOME is unavailable; specify --paper-journal");
    return compact_journals(settings.paper_journal, paper_accounts);
  }
  if (settings.repair_journals) {
    if (settings.paper_journal.empty()) return usage("HOME is unavailable; specify --paper-journal");
    return repair_journals(settings.paper_journal, paper_accounts, settings.repair_dry_run, settings.repair_file);
  }
  if (settings.require_token && settings.tokens.empty() && settings.write_token.empty() && settings.write_token_file.empty())
    return usage("--require-token needs a configured token");
  if ((settings.record_keep_days || settings.record_max_bytes) && (settings.record_dir.empty() || !settings.record_file.empty()))
    return usage("recording retention requires --record-dir without --record");
  const bool token_from_file = settings.write_token.empty() && !settings.write_token_file.empty();
  if (token_from_file) settings.write_token = load_write_token(settings.write_token_file);
  for (const auto& token : settings.tokens)
    if (token.secret == settings.write_token) return usage("Named and legacy tokens must have different secrets");
  if (settings.subscription.underlyings.empty()) return usage("no symbols");
  settings.provider.api_key = env_key_for(settings.provider.name);
  if (settings.massive_dividends && env_key_for("massive").empty())
    return usage("--dividends massive needs MASSIVE_API_KEY");

  if (settings.paper_enabled && settings.paper_journal.empty())
    return usage("HOME is unavailable; specify --paper-journal or --no-paper");
  // A preset's name belongs to its own balance, as over HTTP: on another balance its
  // dollar rules would stay unscaled, and the account could not unlock or reset into it.
  if (settings.paper_cash && settings.plan->id != "practice" && *settings.paper_cash != settings.plan->initial_cash) {
    const auto refusal = "--paper-cash sets only a practice balance; " + settings.plan->id + " starts at " +
                         settings.plan->initial_cash.str();
    return usage(refusal.c_str());
  }
  if (!demo) providers::validate_subscription(settings.provider.name, settings.subscription);
  if (!settings.fallback.name.empty()) {
    providers::validate_subscription(settings.fallback.name, settings.subscription);
    settings.fallback.api_key = env_key_for(settings.fallback.name);
  }
  // A SIGKILLed run leaves its generated days behind; nothing else would remove them.
  // The provider has not made this run's yet, so those named for this PID (a container's
  // openportd is always PID 1) are an earlier run's too.
  providers::remove_orphaned_demo_directories(providers::OwnDirectories::Orphaned);
  // Built, not started: an unknown provider or option is the flags' own error.
  auto provider = settings.fallback.name.empty()
      ? providers::make_provider(settings.provider)
      : providers::make_failover_provider(settings.provider, settings.fallback,
                                          std::chrono::seconds(settings.fallback_seconds.value_or(30)));
  if (const auto* feed = dynamic_cast<providers::DemoProvider*>(provider.get())) {
    if (!settings.explicit_symbols) settings.subscription.underlyings = feed->symbols();
    feed->validate(settings.subscription);
  } else if (const auto* replay = dynamic_cast<providers::ReplayProvider*>(provider.get())) {
    // A recording plays what it recorded unless --symbols chooses some of it.
    if (!settings.explicit_symbols) settings.subscription.underlyings = replay->header().subscription.underlyings;
  }
  // A port another server holds fails now, naming the address and the port: after every
  // flag, the provider's included, is checked, so a usage error never hides behind a busy
  // port; before the crash log, the journals and the engine start, not seconds after them.
  // An --address that is not an IP address is refused by the web server's own start.
  server::check_port(settings.address, settings.port);
  if (settings.crash_log.empty() && !settings.paper_journal.empty())
    settings.crash_log = settings.paper_journal.parent_path() / "crash.log";
  if (!settings.crash_log.empty()) {
    try { startup::install_crash_log(settings.crash_log,
        "openportd " OPENPORT_VERSION " " OPENPORT_BUILD_REVISION " " OPENPORT_BUILD_PLATFORM); }
    catch (const std::exception& error) { std::fprintf(stderr, "openportd: %s\n", error.what()); }
  }

  server::CandleStore::Options candle_options;
  // A live feed's minutes are bounded by the wall clock; demo and replay time runs ahead.
  if (!offline) candle_options.clock = md::now;
  if (settings.candle_dir)
    candle_options.directory = *settings.candle_dir;
  else if (const auto* home = std::getenv("HOME"); home && !offline)
    candle_options.directory = std::filesystem::path(home) / ".openport/candles";
  const auto candles = std::make_shared<server::CandleStore>(candle_options);
  if (const auto error = candles->error(); !error.empty())
    std::fprintf(stderr, "openportd: %s\n", error.c_str());

  // Earnings history and analysis portfolios live beside the candles; replay and the
  // demo keep them in memory, and never record simulated earnings moves.
  const auto state_directory = offline || candle_directory.empty()
      ? std::filesystem::path{} : std::filesystem::absolute(candle_directory).parent_path();
  server::EarningsStore earnings(state_directory.empty() ? std::filesystem::path{} : state_directory / "earnings.json");
  server::AnalysisPortfolios analysis(state_directory.empty() ? std::filesystem::path{} : state_directory / "analysis");
  if (const auto error = earnings.error(); !error.empty()) std::fprintf(stderr, "openportd: %s\n", error.c_str());
  if (const auto error = analysis.error(); !error.empty()) std::fprintf(stderr, "openportd: %s\n", error.c_str());

  server::Engine::Options engine_options;
  const auto notification_config = server::load_notification_config(settings.notify_config, [](const char* name) {
    const auto* value = std::getenv(name);
    return value ? std::string(value) : std::string{};
  });
  // Keep public channel settings visible; each engine applies its forwarding policy.
  if (!settings.sandboxes.capacity && !notification_config.channels.empty())
    engine_options.notifications = std::make_shared<server::Notifications>(notification_config,
        std::make_unique<net::HttpClient>(), server::Notifications::Options{});
  engine_options.candles = candles;
  if (settings.series && !offline)
    engine_options.series = std::make_shared<server::SeriesStore>(series_directory);
  server::Notifications::Options event_options;
  event_options.worker = false;
  // Recent events stay readable (GET /api/notifications/history) after the terminal
  // that would have shown them was closed; memory only, gone at restart.
  event_options.history = server::kNotificationHistory;
  engine_options.event_stream = std::make_shared<server::Notifications>(server::NotificationConfig{}, nullptr, event_options);
  engine_options.analytics.fallback_rate = settings.rate;
  engine_options.analytics.american_model = settings.american_model;
  engine_options.record_file = settings.record_file;
  engine_options.record_dir = settings.record_dir;
  // Fill calibration reads the recorded days the replay picker lists.
  if (!settings.record_dir.empty())
    engine_options.recordings = settings.record_dir;
  else if (const auto* home = std::getenv("HOME"))
    engine_options.recordings = std::filesystem::path(home) / ".openport/recordings";
  engine_options.record_keep_days = settings.record_keep_days;
  engine_options.record_max_bytes = settings.record_max_bytes;
  engine_options.paper_enabled = settings.paper_enabled;
  engine_options.paper_journal = settings.paper_journal;
  engine_options.paper_accounts = paper_accounts;
  if (settings.sandboxes.capacity) engine_options.sandboxes = std::make_shared<server::Sandboxes>(settings.sandboxes);
  // Rules and cash seed new journals only; recovery restores the recorded configuration.
  settings.paper.rules = settings.plan->rules;
  const bool conservative = settings.paper_fill_model == "conservative";
  settings.paper.rules.slippage_ticks = settings.paper_slippage_ticks.value_or(conservative ? 1 : 0);
  settings.paper.rules.fill_latency_ms = settings.paper_fill_latency_ms.value_or(conservative ? 1000 : 0);
  settings.paper.rules.impact_ticks = settings.paper_impact_ticks.value_or(conservative ? 1 : 0);
  settings.paper.rules.inside_fill_percent = settings.paper_fill_model == "midpoint" ? 50 : 0;
  settings.paper.rules.queue_fills = settings.paper_fill_model == "queue";
  settings.paper.rules.queue_seed = settings.paper_queue_seed;
  settings.paper.rules.stop_stress_ticks = settings.paper_stop_stress_ticks;
  settings.paper.rules.stop_stress_percent = settings.paper_stop_stress_percent;
  trading::validate_rules(settings.paper.rules);
  settings.paper.initial_cash = settings.paper_cash.value_or(settings.plan->initial_cash);
  if (settings.paper.initial_cash <= trading::Money{}) return usage("--paper-cash must be positive");
  engine_options.paper = settings.paper;
  engine_options.dividends = settings.dividends;
  engine_options.demo_dividends = !settings.dividends_source;
  engine_options.corporate_actions = settings.corporate_actions;
  // Account groups for copied orders live beside the main journal.
  if (settings.paper_enabled && !settings.paper_journal.empty() && !settings.sandboxes.capacity) {
    try {
      engine_options.account_groups = std::make_shared<server::AccountGroups>(
          std::filesystem::absolute(settings.paper_journal).parent_path() / "account-groups.json");
    } catch (const std::exception& error) {
      std::fprintf(stderr, "openportd: %s\n", error.what());
      return 1;
    }
  }
  if (settings.cboe_soq)
    for (const auto& symbol : settings.subscription.underlyings)
      if (!providers::cboe_soq_index(symbol).empty()) engine_options.published_opening_quotations.push_back(symbol);
  engine_options.events = settings.events;
  engine_options.event_calendar = settings.event_calendar;
  engine_options.write_mode = server::write_mode({settings.address, settings.write_token, settings.allowed_origins, settings.tokens, settings.require_token, engine_options.sandboxes, settings.client_ip_header});
  // An underlying added while running (POST /api/underlyings) gets its chart history too.
  // The web server starts after `history` is set, so no addition can come before it.
  std::unique_ptr<providers::CboeChartHistory> history;
  engine_options.added_underlying = [&history](const std::string& symbol) {
    if (history) history->add(symbol);
  };
  server::Engine engine(*provider, settings.subscription, engine_options);
  engine.start();
  if (settings.history && !offline) {
    history = std::make_unique<providers::CboeChartHistory>(
        settings.subscription.underlyings,
        [candles](const std::string& symbol, providers::CboeChart chart, std::vector<md::Bar> bars) {
          if (chart == providers::CboeChart::Intraday)
            candles->merge_minutes(symbol, bars);
          else
            candles->merge_days(symbol, bars);
        });
    history->start();
  }
  std::unique_ptr<providers::CboeChartHistory> proxy_history;
  if (settings.history && settings.series && !offline) {
    std::vector<std::string> indices;
    for (const auto& symbol : settings.subscription.underlyings) {
      const auto index = analytics::iv_proxy(symbol);
      if (!index.empty() && std::find(indices.begin(), indices.end(), "_" + index) == indices.end())
        indices.push_back("_" + index);
    }
    // SPY's ex-post estimate uses SPX closes and is labelled as a proxy.
    if (std::find(settings.subscription.underlyings.begin(), settings.subscription.underlyings.end(), "SPY") != settings.subscription.underlyings.end() &&
        std::find(settings.subscription.underlyings.begin(), settings.subscription.underlyings.end(), "SPX") == settings.subscription.underlyings.end())
      indices.push_back("SPX");
    providers::CboeChartHistory::Options options;
    options.daily_only = true;
    proxy_history = std::make_unique<providers::CboeChartHistory>(indices,
        [candles](const std::string& symbol, providers::CboeChart, std::vector<md::Bar> bars) {
          candles->merge_days(symbol.starts_with('_') ? symbol.substr(1) : symbol, bars);
        }, options);
    proxy_history->start();
  }
  // Closures the exchange announces reach the calendar without a new build.
  std::unique_ptr<providers::CboeHolidaySchedule> holidays;
  if (settings.cboe_holidays && !offline) {
    holidays = std::make_unique<providers::CboeHolidaySchedule>(md::set_scheduled_days);
    holidays->start();
  }
  // AM settlement values Cboe publishes reach the live accounts as they appear.
  std::unique_ptr<providers::CboeSettlementQuotations> soq;
  if (!engine_options.published_opening_quotations.empty()) {
    soq = std::make_unique<providers::CboeSettlementQuotations>(engine_options.published_opening_quotations,
        [&engine](std::vector<providers::SettlementQuotation> found) {
          std::vector<server::OpeningQuotation> list;
          for (auto& q : found)
            list.push_back({q.underlying, q.date, q.value, "cboe", q.index, q.url});
          engine.set_opening_quotations(std::move(list));
        }, providers::CboeSettlementQuotations::Options{});
    soq->start();
  }
  // Paper trading that cannot start says why here too, not only in the terminal: its
  // journal is held by another openportd, cannot be opened, or is damaged.
  const auto trading_status = engine.status().trading;
  if (settings.paper_enabled && !trading_status.enabled && !trading_status.reason.empty())
    std::fprintf(stderr, "openportd: paper trading is off (%s): %s\n", settings.paper_journal.c_str(),
                 trading_status.reason.c_str());
  // An underlying added while the last openportd ran is not carried again on its own.
  // Whatever an account still has on one is named here, as in that account's warnings.
  for (const auto& account : engine.status().accounts)
    if (const auto view = engine.trading_view(account.id))
      for (const auto& warning : view->warnings)
        if (warning.code == "UNDERLYING_NOT_CARRIED")
          std::fprintf(stderr, "openportd: account %s: %s\n", account.id.c_str(), warning.message.c_str());
  // Plan, cash, fee and fill flags seed only a new journal; one that exists keeps what it
  // recorded. Name each flag that asked for something else rather than run the account
  // the journal holds as if the flags had taken.
  if (const auto main_view = engine.trading_view(); main_view && trading_status.enabled) {
    const auto& kept = main_view->config;
    const auto& wanted = settings.paper;
    const auto& held = kept.rules;
    const auto& asked = wanted.rules;
    std::string ignored;
    for (const auto& [flag, given] : settings.seed_flags) {
      bool differs = false;
      if (flag == "--plan") differs = trading_status.plan_id != settings.plan->id;
      else if (flag == "--paper-cash") differs = kept.initial_cash != wanted.initial_cash;
      else if (flag == "--paper-fee") differs = kept.fee_per_contract != wanted.fee_per_contract;
      else if (flag == "--paper-fill-model")
        differs = held.inside_fill_percent != asked.inside_fill_percent || held.queue_fills != asked.queue_fills ||
                  held.slippage_ticks != asked.slippage_ticks || held.fill_latency_ms != asked.fill_latency_ms ||
                  held.impact_ticks != asked.impact_ticks;
      else if (flag == "--paper-slippage-ticks") differs = held.slippage_ticks != asked.slippage_ticks;
      else if (flag == "--paper-fill-latency-ms") differs = held.fill_latency_ms != asked.fill_latency_ms;
      else if (flag == "--paper-impact-ticks") differs = held.impact_ticks != asked.impact_ticks;
      else if (flag == "--paper-queue-seed") differs = held.queue_seed != asked.queue_seed;
      else if (flag == "--paper-stop-stress-ticks") differs = held.stop_stress_ticks != asked.stop_stress_ticks;
      else if (flag == "--paper-stop-stress-percent") differs = held.stop_stress_percent != asked.stop_stress_percent;
      if (differs) ignored += (ignored.empty() ? "" : ", ") + flag + " " + given;
    }
    if (!ignored.empty())
      std::fprintf(stderr, "openportd: ignored %s: %s already holds a %s account (cash %s, fee %s a contract), and "
                   "these flags seed only a new journal; reset the account (Account page, or POST /api/account/reset) "
                   "to change its rules\n", ignored.c_str(), settings.paper_journal.c_str(),
                   trading_status.plan.empty() ? "custom" : trading_status.plan.c_str(),
                   trading_status.initial_cash.str().c_str(), trading_status.fee_per_contract.str().c_str());
  }
  // Recorded days replay beside the live feed, each with its own paper account.
  server::ReplayHost::Options replay_options;
  replay_options.engine = engine_options;
  replay_options.settings_source = [&engine](std::string_view id) { return engine.trading_view(id); };
  replay_options.scenario_dir = settings.scenario_dir;
  replay_options.recordings = engine_options.recordings;
  server::ReplayHost replays(replay_options);
  server::BacktestHost backtests({settings.paper_journal.parent_path() / "backtests", replay_options.recordings,
      settings.scenario_dir, engine_options.analytics, engine_options.dividends,
      settings.paper_enabled && engine_options.write_mode != "disabled", settings.backtest_keep, settings.backtest_keep_bytes});
  // Dividends from Massive reach the live engine and replays started after them.
  std::unique_ptr<providers::MassiveDividends> dividends;
  if (settings.massive_dividends) {
    std::vector<std::string> tickers;
    for (const auto& symbol : settings.subscription.underlyings)
      if (!md::is_index_underlying(symbol)) tickers.push_back(symbol);
    providers::MassiveDividends::Options options;
    options.api_key = env_key_for("massive");
    dividends = std::make_unique<providers::MassiveDividends>(
        tickers,
        [&engine, &replays](std::vector<providers::MassiveDividend> found) {
          // Two distributions going ex together are paid as one.
          std::map<std::pair<std::string, md::Date>, trading::Money> amounts;
          for (const auto& d : found) {
            try {
              auto& amount = amounts[{d.ticker, d.ex_date}];
              amount = amount + trading::Money::from_double(d.cash_amount);
            } catch (const std::exception&) {
            }
          }
          std::vector<trading::Dividend> list;
          for (const auto& [key, amount] : amounts)
            if (amount > trading::Money{}) list.push_back({key.first, key.second, amount});
          engine.set_dividends(list);
          replays.set_dividends(std::move(list));
        },
        options);
    dividends->start();
  }
  const auto token_file = settings.token_file.empty() ? nullptr : std::make_shared<server::TokenFile>(settings.token_file, settings.write_token);
  server::WebServer web(
      settings.address, settings.port, settings.web_root,
      [&engine, &replays, &backtests, &settings, &earnings, &analysis](const server::ApiRequest& request, server::ApiCompletion complete) {
        if (auto response = server::event_calendar_read(request, settings.event_calendar)) { complete(std::move(*response)); return; }
        if (auto response = server::earnings_request(request, earnings)) { complete(std::move(*response)); return; }
        if (auto response = server::analysis_request(request, analysis, engine)) { complete(std::move(*response)); return; }
        if (backtests.handle(request, engine, complete)) return;
        if (replays.handle(request, complete)) return;
        server::handle_api_async(request, engine, std::move(complete));
      }, settings.allowed_origins, settings.write_token, settings.allowed_hosts, settings.tokens, settings.require_token, engine_options.sandboxes, settings.client_ip_header, token_file);
  web.set_event_stream(engine_options.event_stream);
  std::vector<std::filesystem::path> directories{settings.paper_journal.parent_path(), paper_accounts,
                                                 series_directory, engine_options.recordings, candle_options.directory};
  if (const auto* home = std::getenv("HOME")) directories.emplace_back(home);
  web.set_private_directories(directories);
  // Digests of per-playbook webhook secrets live beside the journal and playbooks.json.
  if (!settings.paper_journal.empty())
    web.set_signal_secrets(std::make_shared<server::SignalSecrets>(
        std::filesystem::absolute(settings.paper_journal).parent_path() / "signal-secrets.json"));
  web.start(settings.threads);
  // Before the banner, so whoever sees it can already stop the server. SIGHUP reloads a
  // --token-file; without one it is the terminal or SSH session closing, and stops the
  // server as SIGINT and SIGTERM do, so it never keeps running unseen.
  startup::handle_stop_signals(token_file != nullptr);

  std::string symbols;
  for (const auto& symbol : settings.subscription.underlyings) {
    symbols += (symbols.empty() ? "" : ", ") + symbol;
  }
  // A link a browser opens: an IPv6 address in brackets, a wildcard bind as localhost.
  std::printf("OpenPort on %s  (provider %s: %s)\n", startup::terminal_url(settings.address, web.port(), "").c_str(),
              std::string(provider->name()).c_str(), symbols.c_str());
  std::printf("web terminal: %s\n", settings.web_root.string().c_str());
  if (std::error_code missing; !std::filesystem::exists(settings.web_root / "index.html", missing))
    std::fprintf(stderr, "openportd: no web terminal at %s (no index.html), so only the API answers; build it "
                 "with npm run build in web/, or pass --web-root DIR\n", settings.web_root.c_str());
  if (settings.paper_enabled) std::printf("paper journal: %s\n", settings.paper_journal.c_str());
  else std::printf("paper trading: off (--no-paper)\n");
  if (engine_options.write_mode == "disabled")
    std::fprintf(stderr, "openportd: writes are off: on %s, which is not loopback, orders need a write token; "
                 "pass --write-token-file PATH or --token-file FILE\n", settings.address.c_str());
  if (token_from_file)
    std::fputs(startup::token_file_notice(settings.write_token_file, settings.address, web.port(),
                                          settings.write_token, settings.token_link).c_str(), stdout);
  std::fflush(stdout);
  if (settings.open && !startup::open_browser(startup::terminal_url(settings.address, web.port(), settings.write_token)))
    std::fprintf(stderr, "openportd: cannot open browser; use --print-url to get the terminal link\n");

  std::string recording_error, recording_warning;
  std::string history_error, proxy_error, series_error;
  std::string holidays_error;
  std::string dividends_error;
  std::string candle_error;
  std::string breaker_error;
  std::string earnings_error;
  std::string soq_error;
  startup::FeedReport feed_report;
  std::uint64_t ticks = 0;
  auto report = [](const std::string& error, std::string& reported) {
    if (!error.empty() && error != reported) std::fprintf(stderr, "openportd: %s\n", error.c_str());
    reported = error;
  };
  while (!startup::stop_requested) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    if (token_file && startup::reload_requested.exchange(false)) (void)token_file->reload();
    if (token_file) (void)token_file->snapshot();
    web.broadcast(server::tick_message(engine, {true, {}}));
    if (auto tick = replays.tick(); !tick.empty()) web.broadcast(tick);
    engine.roll_recording();
    report(engine.recording_error(), recording_error);
    report(engine.recording_warning(), recording_warning);
    const auto status = engine.status();
    report(status.circuit_breaker.error, breaker_error);
    // A failed recording marks every feed as failed; that error is reported above.
    if (recording_error.empty())
      for (const auto& line : feed_report.update(status.underlyings)) std::fprintf(stderr, "openportd: %s\n", line.c_str());
    if (history) report(history->error(), history_error);
    if (proxy_history) report(proxy_history->error(), proxy_error);
    if (engine_options.series) report(engine_options.series->status(md::now()).last_error, series_error);
    if (holidays) report(holidays->error(), holidays_error);
    if (soq) report(startup::opening_quotation_notice(soq->error()), soq_error);
    if (dividends) report(dividends->error(), dividends_error);
    report(candles->error(), candle_error);
    // Each minute: implied moves before the calendar's earnings events, realized ones after.
    if (!offline && ++ticks % 60 == 0) earnings.observe(engine, settings.event_calendar);
    report(earnings.error(), earnings_error);
  }
  std::printf("\nshutting down\n");
  web.stop();
  replays.stop();
  if (history) history->stop();
  if (proxy_history) proxy_history->stop();
  if (holidays) holidays->stop();
  if (soq) soq->stop();
  if (dividends) dividends->stop();
  engine.stop();
  candles->flush();
  if (!settings.record_file.empty() || !settings.record_dir.empty()) {
    const auto stats = engine.recording_stats();
    const double count = static_cast<double>(stats.events);
    std::printf("recording: %llu events, %llu bytes, %.1f ns/event publish, %.2f bytes/event\n",
                static_cast<unsigned long long>(stats.events),
                static_cast<unsigned long long>(stats.bytes),
                count > 0 ? static_cast<double>(stats.publish_nanoseconds) / count : 0,
                count > 0 ? static_cast<double>(stats.bytes) / count : 0);
    if (const auto error = engine.recording_error(); !error.empty()) {
      std::fprintf(stderr, "openportd: %s\n", error.c_str());
      return 1;
    }
  }
  return 0;
}

namespace {
int backtest_cli(int argc, char** argv) {
  using nlohmann::json;
  std::map<std::string, std::string> args;
  for (int index = 1; index < argc; ++index) {
    const std::string key = argv[index];
    if (key != "--backtest" && key != "--plan" && key != "--days" && key != "--recordings" &&
        key != "--scenarios" && key != "--seed" && key != "--out" && key != "--playbooks" &&
        key != "--paper-journal" && key != "--scenario-dir" && key != "--workers")
      throw std::invalid_argument("Unknown backtest option: " + key);
    if (++index == argc || !args.emplace(key, argv[index]).second) throw std::invalid_argument("Missing or repeated option: " + key);
  }
  if (!args.contains("--plan") || !args.contains("--out") || args.at("--out").empty())
    throw std::invalid_argument("Backtests require --plan and --out");
  if (args.contains("--days") + args.contains("--recordings") + args.contains("--scenarios") != 1)
    throw std::invalid_argument("Choose --days, --recordings or --scenarios");
  const auto read = [](const std::filesystem::path& file) {
    std::ifstream input(file);
    if (!input) throw std::invalid_argument("Cannot read " + file.string());
    try {
      return json::parse(input);
    } catch (const json::exception& error) {
      throw std::invalid_argument(file.string() + " is not valid JSON: " + error.what());
    }
  };
  std::filesystem::path catalogue;
  if (args.contains("--playbooks")) catalogue = args.at("--playbooks");
  else if (args.contains("--paper-journal")) catalogue = std::filesystem::path(args.at("--paper-journal")).parent_path() / "playbooks.json";
  else if (const auto* home = std::getenv("HOME")) catalogue = std::filesystem::path(home) / ".openport/playbooks.json";
  else throw std::invalid_argument("Supply --playbooks FILE");
  json body{{"plan", args.at("--plan")}};
  const auto& selectors = args.at("--backtest");
  if (selectors.find(',') == std::string::npos) body["playbook"] = selectors;
  else {
    body["playbooks"] = json::array();
    std::size_t start = 0;
    do {
      const auto end = selectors.find(',', start);
      body["playbooks"].push_back(selectors.substr(start, end == std::string::npos ? end : end - start));
      if (end == std::string::npos) break;
      start = end + 1;
    } while (start <= selectors.size());
  }
  if (!server::find_plan(args.at("--plan"))) {
    std::error_code missing;
    if (!std::filesystem::is_regular_file(args.at("--plan"), missing))
      throw std::invalid_argument("--plan " + args.at("--plan") +
                                  " is neither a plan preset (openportd --help lists them) nor a JSON rules file");
    body["plan"] = read(args.at("--plan"));
  }
  if (args.contains("--workers")) body["workers"] = providers::parse_integer(args.at("--workers"), "--workers", 1, 16);
  std::filesystem::path base;
  if (args.contains("--days")) {
    body["days"] = read(args.at("--days"));
    base = std::filesystem::absolute(args.at("--days")).parent_path();
  } else if (args.contains("--recordings")) {
    base = std::filesystem::absolute(args.at("--recordings"));
    std::vector<std::string> notes;
    body["days"] = json::array();
    for (const auto& file : server::backtest_recordings(base, notes)) body["days"].push_back({{"file", file}});
    for (const auto& note : notes) std::fprintf(stderr, "openportd: %s\n", note.c_str());
  } else {
    body["scenarios"] = providers::parse_integer(args.at("--scenarios"), "--scenarios", 1, 252);
    if (!args.contains("--seed")) throw std::invalid_argument("--scenarios requires --seed");
    body["seed"] = args.at("--seed");
  }
  if (args.contains("--seed") && !args.contains("--scenarios")) throw std::invalid_argument("Use per-day seeds in --days");
  const auto playbooks = read(catalogue);
  if (!playbooks.is_object() || !playbooks.contains("definitions"))
    throw std::invalid_argument(catalogue.string() + " is not a playbook catalogue (it has no \"definitions\")");
  const auto request = server::parse_backtest(body, playbooks,
      providers::load_scenarios(args.contains("--scenario-dir") ? std::filesystem::path(args.at("--scenario-dir")) : std::filesystem::path{}), base, false);
  const auto output = std::filesystem::absolute(args.at("--out"));
  // A hangup cancels the run as SIGINT and SIGTERM do, and still writes its report.
  startup::handle_stop_signals(false);
  const auto report = server::run_backtest(request, output.string() + ".d", startup::stop_requested);
  server::write_backtest_report(output, report);
  std::fprintf(stdout, "%s\nReport: %s\n", std::string(server::kBacktestLabel).c_str(), output.c_str());
  return report.at("status") == "completed" ? 0 : report.at("status") == "cancelled" ? 130 : 1;
}
}

int main(int argc, char** argv) {
  if (argc > 1 && std::string_view(argv[1]) == "--verify-run" && argc != 3) {
    std::fprintf(stderr, "openportd: --verify-run takes exactly one JOURNAL\n");
    return 2;
  }
  if (argc == 3 && std::string_view(argv[1]) == "--verify-run") {
    std::error_code ec;
    (void)std::filesystem::file_size(argv[2], ec);
    if (!ec) {
      const auto estimate = openport::server::verification_cost(std::filesystem::path(argv[2]));
      std::fprintf(stderr, "Verification estimate: %llu seconds or more (hardware and input dependent)\n",
          static_cast<unsigned long long>(estimate.at("estimated_seconds").get<std::uint64_t>()));
      if (!estimate.at("warning").is_null()) std::fprintf(stderr, "%s\n", estimate.at("warning").get<std::string>().c_str());
    }
    const auto result = openport::server::verify_run(argv[2]);
    std::fprintf(result.matched ? stdout : stderr, "%s\n", result.message.c_str());
    return result.matched ? 0 : 1;
  }
  try {
    for (int index = 1; index < argc; ++index)
      if (std::string_view(argv[index]) == "--backtest") return backtest_cli(argc, argv);
    for (int i = 1; i < argc; ++i)
      if (std::string_view(argv[i]) == "--import-day") return import_command(argc, argv);
    return run(argc, argv);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "openportd: %s\n", error.what());
    return 2;
  } catch (...) {
    std::fprintf(stderr, "openportd: unknown startup failure\n");
    return 2;
  }
}
