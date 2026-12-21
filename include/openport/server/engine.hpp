#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "openport/analytics/chain_analytics.hpp"
#include "openport/analytics/chain_book.hpp"
#include "openport/md/event_queue.hpp"
#include "openport/md/provider.hpp"
#include "openport/md/recording.hpp"
#include "openport/md/recording_directory.hpp"
#include "openport/server/account_groups.hpp"
#include "openport/server/candles.hpp"
#include "openport/server/series.hpp"
#include "openport/analytics/volatility.hpp"
#include "openport/server/desk.hpp"
#include "openport/server/notifications.hpp"
#include "openport/providers/replay.hpp"
#include "openport/trading/dividends.hpp"

namespace openport::server {

struct UnderlyingHealth {
  md::FeedState state = md::FeedState::Connecting;
  std::string message;
  md::Timestamp last_success = 0;  ///< local receipt time, never the delayed market-data clock
  std::string last_error;
  md::Timestamp last_error_time = 0;
  std::string feed;  ///< the feed a failover names for it; empty for a single feed
};

/// The backup feed behind `--fallback-provider`, when one is configured.
struct FallbackInfo {
  std::string primary;
  std::string backup;
  std::chrono::seconds after{0};
};

/// A consistent picture of the feed and the engine for the status endpoint.
struct EngineStatus {
  CircuitBreakerStatus circuit_breaker;
  TradingStatus trading;  ///< The main account's.
  std::vector<AccountStatus> accounts;  ///< Every account, the main one first.
  std::string provider;
  std::optional<FallbackInfo> fallback;
  md::Capabilities capabilities;
  md::FeedState feed_state = md::FeedState::Connecting;
  std::string feed_message;
  md::Timestamp feed_updated = 0;
  std::size_t queue_depth = 0;
  std::uint64_t coalesced_events = 0;
  std::uint64_t dropped_events = 0;
  bool overloaded = false;
  std::uint64_t events = 0;
  double events_per_second = 0.0;
  double analytics_ms = 0.0;  ///< time the last analytics pass took
  std::size_t contracts = 0;
  std::size_t nonstandard_contracts = 0;
  md::Timestamp started = 0;  ///< on the engine's clock, a recording's for a replay
  /// Wall time since the engine started, whatever clock its market data keeps.
  std::chrono::steady_clock::duration uptime{};
  std::map<std::string, UnderlyingHealth> underlyings;
};

/// The most underlyings a running server carries once it adds some at runtime, those it
/// started with included: an addition past it is refused.
inline constexpr std::size_t kMaxUnderlyings = 32;
/// Underlying changes waiting for the engine thread; more are refused until it takes them.
inline constexpr std::size_t kUnderlyingInbox = 16;

/// The underlyings a source carries and whether they can change while it runs.
struct UnderlyingSubscription {
  bool live = false;  ///< Underlyings can be added and removed now.
  std::string reason;  ///< Why not, when they cannot.
  std::vector<std::string> configured;  ///< Those it started with (--symbols): fixed until a restart.
  std::vector<std::string> added;  ///< Those added since, oldest first. Not kept across a restart.
  std::size_t limit = kMaxUnderlyings;
};
/// One underlying to add to or remove from a running engine's subscription.
struct UnderlyingChange {
  std::string symbol;
  bool add = true;
};
/// What a change did: 201 added, 200 removed or already as asked, otherwise an error
/// status and code. The subscription is as it stands after the change.
struct UnderlyingReply {
  int status = 200;
  std::string code;
  std::string message;
  UnderlyingSubscription subscription;
};
using UnderlyingCompletion = std::function<void(UnderlyingReply)>;

/// Read-only view of the engine's results. The HTTP API depends only on this, so it
/// can be tested without a provider or a thread.
class MetricsSource {
 public:
  virtual ~MetricsSource() = default;
  [[nodiscard]] virtual std::vector<std::string> symbols() const = 0;
  /// nullptr until the first analytics pass for `symbol` has run.
  [[nodiscard]] virtual std::shared_ptr<const analytics::UnderlyingMetrics> metrics(
      const std::string& symbol) const = 0;
  [[nodiscard]] virtual EngineStatus status() const = 0;
  [[nodiscard]] virtual Notifications* notifications() const { return nullptr; }
  /// Public settings remain visible even when this source cannot forward events.
  [[nodiscard]] virtual const Notifications* configured_notifications() const { return notifications(); }
  /// The local event channel (/ws/events), which keeps each account's recent events;
  /// nullptr when this source has none.
  [[nodiscard]] virtual const Notifications* event_stream() const { return nullptr; }
  [[nodiscard]] virtual Sandboxes* sandboxes() const { return nullptr; }
  /// Named groups of accounts that copied orders fan out to; nullptr when not offered.
  [[nodiscard]] virtual AccountGroups* account_groups() const { return nullptr; }
  [[nodiscard]] virtual md::Timestamp wall_time() const { return md::now(); }
  /// The main account's publication.
  [[nodiscard]] virtual std::shared_ptr<const TradingView> trading_view() const { return {}; }
  /// A named account's publication; the main account's for an empty id. Null when unknown.
  [[nodiscard]] virtual std::shared_ptr<const TradingView> trading_view(std::string_view account) const {
    return account.empty() || account == kMainAccount ? trading_view() : nullptr;
  }
  /// Supplied labels for the volatility view; they do not affect trading.
  [[nodiscard]] virtual std::vector<analytics::EventLabel> events() const { return {}; }
  [[nodiscard]] virtual std::vector<trading::PlanEvent> event_calendar() const { return {}; }
  /// Price history for charts and realized volatility; nullptr when absent.
  [[nodiscard]] virtual const CandleStore* candles() const { return nullptr; }
  [[nodiscard]] virtual const SeriesStore* series() const { return nullptr; }
  /// The option tape; nullptr when this source keeps none.
  [[nodiscard]] virtual const FlowTape* flow() const { return nullptr; }
  /// False means unavailable or full. Completion runs on the engine thread;
  /// network callers must dispatch it onto their own executor.
  virtual bool post_trading(TradingCommand, TradingCompletion) { return false; }
  /// The underlyings this source carries and whether they can change while it runs.
  [[nodiscard]] virtual UnderlyingSubscription underlying_subscription() const {
    UnderlyingSubscription fixed;
    fixed.reason = "This source's underlyings are fixed";
    fixed.configured = symbols();
    return fixed;
  }
  /// Queues adding or removing one underlying. False when this source takes no changes
  /// or its inbox is full; completion runs on the engine thread, as post_trading's.
  virtual bool post_underlying(UnderlyingChange, UnderlyingCompletion) { return false; }
  /// Where recorded trading days are kept, which fill calibration reads; empty for none.
  [[nodiscard]] virtual std::filesystem::path recordings_directory() const { return {}; }
};

/// Owns the provider's event stream: applies every event to the chain book on one
/// thread, and re-runs the analytics at a fixed cadence for each underlying whose
/// data changed. Results are published as immutable snapshots, so readers on other
/// threads never block the engine for longer than a pointer copy.
class Engine final : public MetricsSource {
 public:
  struct Options : Desk::Options {
    std::vector<trading::PlanEvent> event_calendar;
    std::shared_ptr<Notifications> notifications;
    /// Local event channel, independent of outbound delivery and simulated-feed opt-in.
    std::shared_ptr<Notifications> event_stream;
    std::chrono::milliseconds analytics_interval{1000};
    std::size_t command_capacity = 256;
    /// Revision 4 demo accounts use the generated calendar unless a source is explicit.
    bool demo_dividends = true;
    /// Groups of accounts copied orders fan out to; absent offers none.
    std::shared_ptr<AccountGroups> account_groups;
    /// Called on the engine thread once an underlying is added while running; openportd
    /// fetches its chart history. It must return at once.
    std::function<void(const std::string&)> added_underlying;
    std::filesystem::path record_file;
    md::RecordingSink::Options recording;
    std::filesystem::path record_dir;
    /// Recorded days fill calibration looks quotes up in (the replay picker's directory).
    std::filesystem::path recordings;
    unsigned record_keep_days = 0;
    std::uint64_t record_max_bytes = 0;
    /// Volatility history written by the live engine only; replays and the demo reset it.
    std::function<md::Timestamp()> clock = md::now;
    /// Monotonic cadence for publishing receipt timestamps, independent of wall-clock jumps.
    std::function<std::chrono::steady_clock::time_point()> monotonic_clock =
        std::chrono::steady_clock::now;
    /// Injectable so failure to create the consumer thread can be tested.
    std::function<std::thread(std::function<void()>)> launch = [](std::function<void()> run) {
      return std::thread(std::move(run));
    };
  };

  /// How far after the system clock a live feed's event may be stamped. A later one is
  /// refused before it is recorded, queued or applied.
  static constexpr md::Timestamp kMaxEventLead = 5 * md::kNanosPerMinute;

  Engine(md::Provider& provider, md::Subscription subscription, Options options);
  ~Engine() override;
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  /// One attempt per instance; construct a new Engine to restart.
  /// Returns after paper journal initialization; failures are reported in status.
  void start();
  void stop();
  /// Flush already-published events through analytics and account publication,
  /// including pending journal syncs for replays.
  /// The provider waits interruptibly, so shutdown and startup failure cannot deadlock.
  [[nodiscard]] std::future<void> synchronize();
  /// Replaces dividends for day rollovers and American analytics (Options::dividends
  /// at first), as a fetcher learns of new ones. Thread-safe.
  void set_dividends(std::vector<trading::Dividend> dividends);
  /// Replaces the published special opening quotations live AM settlement reads, as a
  /// fetcher learns of them (Options::published_opening_quotations). Thread-safe.
  void set_opening_quotations(std::vector<OpeningQuotation> quotations);

  [[nodiscard]] std::vector<std::string> symbols() const override;
  [[nodiscard]] std::shared_ptr<const analytics::UnderlyingMetrics> metrics(
      const std::string& symbol) const override;
  [[nodiscard]] EngineStatus status() const override;
  [[nodiscard]] Notifications* notifications() const override { return options_.notifications.get(); }
  [[nodiscard]] const Notifications* configured_notifications() const override { return configured_notifications_.get(); }
  [[nodiscard]] const Notifications* event_stream() const override { return options_.event_stream.get(); }
  [[nodiscard]] Sandboxes* sandboxes() const override { return options_.sandboxes.get(); }
  [[nodiscard]] md::Timestamp wall_time() const override { return options_.clock(); }
  [[nodiscard]] std::shared_ptr<const TradingView> trading_view() const override;
  [[nodiscard]] std::shared_ptr<const TradingView> trading_view(std::string_view account) const override;
  [[nodiscard]] std::vector<analytics::EventLabel> events() const override { return options_.events; }
  [[nodiscard]] std::vector<trading::PlanEvent> event_calendar() const override { return options_.event_calendar; }
  [[nodiscard]] const CandleStore* candles() const override { return options_.candles.get(); }
  [[nodiscard]] const SeriesStore* series() const override { return options_.series.get(); }
  [[nodiscard]] const FlowTape* flow() const override { return options_.flow.get(); }
  [[nodiscard]] AccountGroups* account_groups() const override { return options_.account_groups.get(); }
  bool post_trading(TradingCommand command, TradingCompletion completion) override;
  /// Live when the provider takes a new list while running (the polled feeds) and this is
  /// neither a replay nor the demo market. A recording keeps the underlyings it started
  /// with: one added later is not recorded, so every replay plays a fixed set.
  [[nodiscard]] UnderlyingSubscription underlying_subscription() const override;
  /// Adds an underlying, or removes one added earlier that no account holds, works or
  /// watches, on the engine thread. The underlyings the engine started with stay.
  bool post_underlying(UnderlyingChange change, UnderlyingCompletion completion) override;
  [[nodiscard]] std::filesystem::path recordings_directory() const override { return options_.recordings; }
  [[nodiscard]] md::RecordingStats recording_stats() const;
  [[nodiscard]] std::string recording_error() const;
  /// Retention problems for --record-dir; recording continues.
  [[nodiscard]] std::string recording_warning() const;
  void roll_recording();

 private:
  using PendingCommand = Desk::PendingCommand;
  struct PendingReplay {
    providers::ReplayBatch batch;
    std::promise<void> done;
  };
  struct PendingUnderlying {
    UnderlyingChange change;
    UnderlyingCompletion completion;
  };
  /// An underlying added while running, and when: its feed is overdue only from then.
  struct Added {
    std::string symbol;
    md::Timestamp at = 0;
  };
  [[nodiscard]] bool live_subscription() const;
  [[nodiscard]] std::string fixed_subscription() const;
  /// Engine thread: applies one change and completes it.
  void apply_underlying(PendingUnderlying& pending);
  /// Engine thread: tells the accounts which underlyings running additions carry.
  void carry_added();
  /// Engine thread: the accounts holding, working or watching anything on `symbol`,
  /// their orders' triggers and running playbooks included.
  [[nodiscard]] std::vector<std::string> accounts_using(const std::string& symbol) const;
  /// When `symbol`'s feed was first owed an update: the engine's start, or its addition.
  /// mutex_ held, or on the engine thread, which alone writes added_.
  [[nodiscard]] md::Timestamp watched_since(const std::string& symbol, md::Timestamp started) const;
  std::future<void> consume_replay(providers::ReplayBatch batch);
  void run();
  void publish_desk();
  void refresh_analytics();
  /// Publishes how long an analytics pass begun at `pass` took when it recomputed
  /// anything, and the event rate once a second.
  void publish_rates(std::chrono::steady_clock::time_point pass, bool recomputed);
  void update_health(const md::Event& event, md::Timestamp received);
  [[nodiscard]] std::string notification_account(std::string_view account) const;

  md::Provider& provider_;
  md::Subscription subscription_;
  Options options_;
  std::shared_ptr<Notifications> configured_notifications_;
  md::EventQueue queue_;
  std::unique_ptr<md::RecordingSink> recorder_;
  std::unique_ptr<md::RecordingDirectory> daily_recorder_;
  /// What a provider publishes into, ahead of the recorder and the queue. No feed sends
  /// an event from the future: one stamped more than kMaxEventLead after the system
  /// clock (a unit or epoch error, an upstream glitch) would move the market clock, and
  /// every paper account's clock and journal, past it for good. It is refused and
  /// reported as the underlying's last error.
  class Ingress final : public md::EventSink {
   public:
    explicit Ingress(Engine& owner) : owner_(owner) {}
    void publish(md::Event event) override;
    /// From now on the events of an underlying added while running bypass the recorder.
    void extend() { extended_.store(true, std::memory_order_release); }
    md::EventSink* next = nullptr;  ///< set before the provider starts
   private:
    /// Whether a recording keeps `event`: one of the underlyings the engine started
    /// with, or of none (a feed-wide status or halt), as a replay of it would read it.
    bool recorded(const md::Event& event);
    Engine& owner_;
    std::atomic<bool> extended_{false};
    std::mutex ids_mutex_;
    std::unordered_set<md::InstrumentId> unrecorded_;  // ids_mutex_: contracts of later underlyings
  };
  struct Refusal {
    std::uint64_t count = 0;
    std::string message;
    std::string underlying;  ///< empty when the event names none, as an option's
    md::Timestamp time = 0;  ///< on the receipt clock, as health keeps its times
  };
  Ingress ingress_{*this};
  mutable std::mutex refusal_mutex_;
  Refusal refusal_;  // refusal_mutex_
  Desk desk_;  // engine thread only
  std::set<std::string> notification_accounts_;  // engine thread; forgotten after joining it

  std::unique_ptr<SeriesWorker> series_worker_;
  std::thread thread_;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> shutting_down_{false};  ///< Set before the provider stops, unlike stopping_.
  bool started_ = false;
  bool provider_started_ = false;

  mutable std::mutex mutex_;  // guards everything below
  std::map<std::string, std::shared_ptr<const analytics::UnderlyingMetrics>> metrics_;
  EngineStatus status_;
  std::map<std::string, std::shared_ptr<const TradingView>, std::less<>> trading_views_;

  std::mutex sync_mutex_;
  std::vector<std::promise<void>> synchronizations_;
  std::mutex command_mutex_;
  std::deque<PendingCommand> commands_;
  std::deque<PendingReplay> replay_batches_;
  std::deque<PendingUnderlying> underlying_changes_;  // command_mutex_
  providers::ReplayProvider* replay_ = nullptr;
  bool demo_ = false;
  std::uint64_t next_command_ = 1;
  bool accepting_commands_ = false;
  bool accepting_underlyings_ = false;  // command_mutex_
  std::vector<Added> added_;  // mutex_; only the engine thread writes it
  std::set<std::string> dropped_;  // engine thread: removed while running, not added since

  std::mutex dividends_mutex_;
  std::optional<std::vector<trading::Dividend>> pending_dividends_;
  std::optional<std::vector<OpeningQuotation>> pending_quotations_;

  // Engine thread only: quote receipt never locks the reader-facing status mutex.
  std::map<std::string, UnderlyingHealth> health_;
  std::set<std::string> stalled_;
  md::Timestamp feed_updated_ = 0;
  bool health_dirty_ = false;
  bool health_changed_ = false;
  std::uint64_t events_ = 0;
  std::uint64_t events_at_last_rate_ = 0;
  std::chrono::steady_clock::time_point last_rate_time_;
  /// Set by start(). A replay's clock reads 0 until its first event, so its
  /// start on that clock cannot say whether the engine is running.
  std::optional<std::chrono::steady_clock::time_point> started_at_;  // mutex_
};

}  // namespace openport::server
