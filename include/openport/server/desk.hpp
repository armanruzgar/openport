#pragma once

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "openport/analytics/chain_book.hpp"
#include "openport/md/provider.hpp"
#include "openport/md/recording.hpp"
#include "openport/server/candles.hpp"
#include "openport/server/flow.hpp"
#include "openport/server/paper.hpp"
#include "openport/trading/dividends.hpp"
#include "openport/analytics/volatility.hpp"

namespace openport::server {
class Playbooks;
class SeriesStore;
class Sandboxes;

/// A published special opening quotation (SOQ): the value an AM-settled underlying's
/// options settle on for a date, with where it was published: the publisher's record
/// for that date (Cboe's daily history row), never a delayed quote of the index.
struct OpeningQuotation {
  std::string underlying;
  md::Date date;
  double value = 0;
  std::string provider;
  std::string index;
  std::string url;
};

/// The replay driver this build records in a reproducible run's start input. Each
/// driver keeps every behaviour of the ones before it and adds one, an option of
/// Desk::Options; a run re-executes (to verify, resume or restart) with the options of
/// the driver it recorded, so its fills and hashes reproduce. A new driver raises this
/// and adds its option to the table set_replay_driver and replay_driver read
/// (desk.cpp), and nothing else.
inline constexpr int kReplayDriver = 14;

/// What an account has on each underlying it depends on, by underlying: "positions",
/// "shares", "working orders" (their chains and share orders included), "order
/// triggers" that watch another underlying, and "alerts" that can still fire.
[[nodiscard]] std::map<std::string, std::set<std::string>> underlyings_in_use(const trading::TradingSnapshot& snapshot);

/// Single-owner market-to-account kernel. The caller supplies both clocks and
/// drain boundaries; this class has no threads, queue, HTTP or clock reads.
class Desk {
 public:
  struct Options {
    std::shared_ptr<Sandboxes> sandboxes;
    std::string initial_actor = "system";
    std::string initial_playbooks;  ///< Replay provenance snapshot; empty loads the journal sibling.
    std::shared_ptr<SeriesStore> series;
    std::string run_input;  ///< Canonical provenance JSON; empty for legacy/live desks.
    std::string run_id;     ///< The run's id, named in its exports; empty without one.
    /// A replay run records where play began in its start input: 0 for the open, or its
    /// start_at time. Unset for runs from before it was recorded, whose start is unknown.
    std::optional<md::Timestamp> run_start_at;
    /// A restarted run's {"kind":"restart"} input, recorded once the source run's
    /// retained inputs have re-executed. Empty for every other run.
    std::string run_restart;
    bool paper_enabled = true;
    bool replay = false;  ///< Publish the replay market clock and keep halt state isolated.
    md::Timestamp replay_start = 0, replay_end = 0;  ///< Last complete market batch for pending-setting guidance.
    /// Driver 2, recorded in a run's start input: the driver applies every underlying's
    /// snapshot of one market time as one batch, and each underlying's quotes are offered
    /// at the market time its own snapshot arrived. False reproduces older runs, whose
    /// driver batched each snapshot alone and offered every vouched quote at the latest time.
    bool instant_batches = true;
    /// Driver 3, which builds on driver 2 and applies only with instant_batches: a new
    /// trading date's first batch rolls each account over on the finished day's closing
    /// marks before that batch's quotes. False reproduces older runs, which rolled over
    /// after them, so the finished day's P&L by Greek took the overnight move.
    bool closing_rollover = true;
    /// Driver 4, which builds on driver 3 and applies only with it: a command's run input
    /// is recorded before the transactions it causes, at each account's own time so that
    /// it moves no clock, and a journal a crash cut off between them still verifies.
    /// False reproduces older runs, which recorded it after them.
    bool inputs_first = true;
    /// Driver 5 settles AM positions on their expiry date's first print at or after
    /// 09:30 ET in demo and replay. False preserves drivers 1–4's manual AM import.
    bool opening_settlement = true;
    /// Live accounts settle these underlyings' AM options on their published special
    /// opening quotation (set_opening_quotations), keeping manual import as the fallback.
    /// Demo and replay runs keep their opening print.
    std::vector<std::string> published_opening_quotations;
    /// Driver 6 labels automatic time-stop cancellations. Drivers 1–5 retain
    /// USER_CANCEL, including their journal bytes during offline verification.
    bool playbook_cancel_labels = true;
    bool revised_evaluation = true; ///< Driver 7 fixes evaluation and payout rules.
    bool revised_fills = true; ///< Driver 8 fixes fills, stops, walks and flatten closes.
    /// Driver 9 fixes splits, dividends, financing and adjusted series' portfolio margin.
    bool revised_corporate_actions = true;
    /// Driver 10 fixes working share orders: client IDs per attempt, an OCO pair
    /// checked and reserved as one, and stops that trigger only in their session.
    bool revised_share_orders = true;
    /// Driver 11 fixes order and account upkeep: share orders a rule stops opening
    /// cancelled with the option orders, a re-armed exit waiting for new size, exact
    /// pin-risk deliveries, settlement marks, a reset after the day's end and bounded
    /// order change histories.
    bool revised_lifecycle = true;
    /// Driver 12 records where every attempt's stock fills start, so a share round trip
    /// opened before a reset at the reset's own market time stays with its attempt.
    bool revised_share_attempts = true;
    /// Driver 13 gives the exact margin allocation a few milliseconds' work, its
    /// exact checks counted with its pivots, before the bounded allocator answers.
    bool revised_margin_budget = true;
    /// Driver 14 makes closing orders and share exits follow the position they close,
    /// and corrects the payout cap, floor warning, settlement fee attribution, broad-based
    /// index margin, and the splits and AM settlements automation reads history and sigma over.
    bool revised_closes = true;
    /// Optional run-start capability. Absent on older runs, preserving their fills.
    bool opening_rule_checks = true;
    /// Optional run-start capability: older runs journal the entire input maps.
    bool compact_opening_rule_inputs = true;
    bool exact_margin = true; ///< Recorded allocation algorithm; false for older runs.
    std::filesystem::path paper_journal;  ///< The main account. Empty only for explicit in-process simulations.
    /// More named accounts, one journal each (<id>.jsonl, named in <id>.name). Empty for none.
    std::filesystem::path paper_accounts;
    trading::SessionConfig paper;
    /// Dividends every account pays on held shares at the rollover into each ex-date.
    std::vector<trading::Dividend> dividends;
    /// Splits for day rollovers; recorded runs keep them as an input when given.
    std::vector<trading::CorporateAction> corporate_actions;
    std::vector<analytics::EventLabel> events;
    std::shared_ptr<trading::Journal> paper_sink;  ///< Optional in-process test/simulation sink.
    /// A saved replay run to continue, read from paper_journal: the main account starts
    /// afresh and re-executes the run's recorded inputs in order, each batch's boundary
    /// checked against the batch the driver delivers, and its transactions are compared
    /// with the journal's until they reach its end, after which they append to it.
    std::shared_ptr<const trading::JournalRecovery> resume;
    trading::FileJournal::Hooks journal_io;  ///< Injectable I/O only; replay selects the sync policy.
    std::string write_mode = "open";
    analytics::AnalyticsOptions analytics;
    std::shared_ptr<CandleStore> candles;
    /// Time and sales: the feed's option prints, or the demo market's labelled
    /// simulated ones. Null keeps no tape.
    std::shared_ptr<FlowTape> flow;
    std::function<void(std::string_view, const EquitySample&)> equity_sample;
  };
  struct PendingCommand {
    std::uint64_t sequence;
    TradingCommand command;
    TradingCompletion completion;
  };

  Desk(std::string provider, md::Capabilities capabilities, md::Subscription subscription, Options options);
  void start_trading();
  void expire_sandboxes(const std::vector<std::string>& expired);
  void halt() { stopping_ = true; }
  void stop() { halt(); flush_journals(); accounts_.clear(); }
  /// Owner-thread durability barrier. A failed sync disables that account.
  void flush_journals();
  void set_dividends(std::vector<trading::Dividend> dividends);
  /// Replaces the splits day rollovers apply (Options::corporate_actions at first).
  void set_corporate_actions(std::vector<trading::CorporateAction> actions);
  /// The underlyings carried besides the subscription's own (added while running). An
  /// account that depends on one not carried is warned (UNDERLYING_NOT_CARRIED).
  void set_added_underlyings(std::vector<std::string> added);
  /// Whether a playbook `account` stages or trades automatically reads `symbol`.
  [[nodiscard]] bool playbook_watches(const std::string& account, const std::string& symbol) const;
  /// Replaces the published opening quotations AM settlement reads (see Options).
  void set_opening_quotations(std::vector<OpeningQuotation> quotations);
  void set_publication_sink(std::function<void(std::string_view, const TradingView&)> sink) {
    publication_sink_ = std::move(sink);
  }
  void set_removal_sink(std::function<void(const std::string&)> sink) { removal_sink_ = std::move(sink); }
  void observe(const md::Event& event);
  bool refresh_analytics();
  void apply_analytics(std::shared_ptr<const analytics::UnderlyingMetrics> result, md::Timestamp time);
  void update_trading(const std::vector<md::Event>& batch, std::deque<PendingCommand>& commands,
                      md::Timestamp driver_time);
  void apply_command(PendingCommand& pending, md::Timestamp market_time, md::Timestamp driver_time);
  /// Begin a later recording while keeping the account and candle history.
  void replay_source(const std::string& input, const md::RecordingHeader& header);
  /// Records that a restarted run continues from here; verification replays it in place.
  void replay_restart(const std::string& input);
  /// Applies one driven batch: its events, an analytics pass and the accounts' trading.
  /// Returns whether the analytics pass recomputed anything.
  bool replay_batch(const std::vector<md::Event>& batch, md::Timestamp driver_time, md::Timestamp boundary_time = 0);
  void command(TradingCommand command, TradingCompletion completion, md::Timestamp time, md::Timestamp driver_time);
  [[nodiscard]] bool active() const;
  /// Whether `batch` holds market data an account trades on at once: a quote of a contract
  /// it holds, works or has an alert on (with queue fills, also a print or volume of one it
  /// holds or works), a price of shares it holds, works or can be delivered, or, while any
  /// account has one of those, a halt, an official close or a completed snapshot. Its marks,
  /// valuations and clock otherwise move with the next analytics pass, which a live driver
  /// need not run for each batch.
  [[nodiscard]] bool affects_trading(const std::vector<md::Event>& batch) const;
  [[nodiscard]] md::Timestamp market_time() const { return market_time_; }
  [[nodiscard]] const analytics::ChainBook& book() const { return book_; }
  [[nodiscard]] const auto& publications() const { return metrics_; }
  [[nodiscard]] const auto& views() const { return trading_views_; }
  [[nodiscard]] const auto& accounts() const { return account_statuses_; }
  [[nodiscard]] const auto& trading_status() const { return trading_status_; }
  [[nodiscard]] const auto& breaker() const { return breaker_; }
  [[nodiscard]] std::shared_ptr<const analytics::UnderlyingMetrics> metrics(const std::string& symbol) const;
  [[nodiscard]] std::shared_ptr<const TradingView> trading_view(std::string_view account = {}) const;

 private:
  std::function<void(std::string_view, const TradingView&)> publication_sink_;
  std::function<void(const std::string&)> removal_sink_;
  /// One paper account: a reducer and its journal. Single-owner state.
  struct PaperAccount {
    std::string id;
    std::string name;
    std::unique_ptr<trading::TradingSession> session;
    std::string failure;  ///< Why it cannot trade; empty while it can.
    std::unique_ptr<EquityStore> equity;
    std::shared_ptr<const trading::TradingSnapshot> sampled_snapshot;
    std::shared_ptr<trading::Journal> journal;
    bool archived = false;
    std::optional<AccountDamage> damaged = {};
    /// `failure` is one market batch's: its transaction changed nothing and the journal
    /// is sound, so the next batch is tried and a good one clears it.
    bool retry = false;
    /// Whether market batches still reach it.
    [[nodiscard]] bool live() const { return !archived && session && (failure.empty() || retry); }
  };
  PaperAccount* find_account(std::string_view id);
  void create_account(const TradingCommand& command, TradingReply& reply);
  void manage_account(const TradingCommand& command, TradingReply& reply);
  void observe_trading(const md::Event& event);
  void observe_flow(const md::Event& event);
  void publish_trading();
  void record_input(const std::string& input, const std::string& actor = "system", bool at_account_time = false);
  /// Whether a reproducible run records `command` as an input: every one a trader sends but a preview.
  [[nodiscard]] bool recorded_input(const TradingCommand& command) const;
  void record_command(const TradingCommand& command, md::Timestamp driver_time);
  void price_stock_command(TradingCommand& command, md::Timestamp driver_time);
  [[nodiscard]] trading::Decision counter_position_gate(const PaperAccount& account,
      const std::map<std::string, double>& direction, md::Timestamp time) const;
  [[nodiscard]] std::vector<trading::CounterExposure> counter_exposures(const PaperAccount& account,
      md::Timestamp time) const;
  [[nodiscard]] std::optional<std::int64_t> option_volume(const std::string& symbol, md::Timestamp time) const;
  /// Contracts traded in the minute before `time`: the cumulative volume reported
  /// within that minute less the last one reported a minute or more before, on
  /// the same market date; absent without both reports.
  [[nodiscard]] std::optional<std::int64_t> minute_volume(const std::string& symbol, md::Timestamp time) const;
  [[nodiscard]] std::optional<trading::OpeningRuleInputs> opening_rule_inputs(const PaperAccount& account,
      md::Timestamp time) const;
  /// What traded in `batch`, for an account with queue fills; empty otherwise.
  [[nodiscard]] trading::MarketActivity market_activity(const PaperAccount& account, const std::vector<md::Event>& batch) const;
  [[nodiscard]] trading::Decision opening_gate(const PaperAccount& account, const trading::OrderRequest& order,
      md::Timestamp time, const trading::PreviewMarket& market = {},
      const std::map<std::string, trading::Quantity>& preceding = {}) const;
  /// Re-executes a resumed run's recorded inputs up to its next boundary.
  void replay_recorded();
  /// Stops every account of a resumed run whose inputs no longer match its recording.
  void resume_failed(const std::string& reason);

  std::deque<std::string> resume_inputs_;  ///< A resumed run's inputs still to re-execute.
  std::string pending_restart_;  ///< options_.run_restart until it is recorded.
  [[nodiscard]] bool inputs_first() const {
    return options_.instant_batches && options_.closing_rollover && options_.inputs_first;
  }
  /// `input_recorded`: Desk::command recorded it already, before the quotes it takes.
  void apply_command(PendingCommand& pending, md::Timestamp market_time, md::Timestamp driver_time, bool input_recorded);
  [[nodiscard]] std::string opening_source() const;
  void sample_equity(PaperAccount& account);
  void evaluate_playbooks(md::Timestamp driver_time, std::string_view only_account = {}, std::string_view only_playbook = {});
  void playbook_command(const TradingCommand& command, TradingReply& reply, md::Timestamp driver_time);
  std::shared_ptr<Playbooks> playbooks_;
  bool playbook_running_ = false;
  std::uint64_t analytics_generation_ = 0;  ///< Counts published analytics results.
  std::uint64_t playbook_generation_ = 0;   ///< The generation playbooks last evaluated.
  std::map<std::string, std::pair<std::uint64_t, std::string>> playbook_publications_;  ///< By account, at a revision.
  /// Stops one account after a journal or integration failure; the others carry on.
  void fail_trading(PaperAccount& account, std::string reason);

  Options options_;
  bool scenario_source_ = false;
  std::optional<RunIdentity> run_;  ///< What options_.run_input replays, for exports.
  std::string provider_;
  md::Subscription subscription_;
  std::vector<std::string> added_underlyings_;
  md::Capabilities capabilities_;
  analytics::ChainBook book_;
  /// Recent cumulative volume reports by instrument, oldest first, for minute_volume.
  std::map<md::InstrumentId, std::deque<std::pair<md::Timestamp, double>>> volume_reports_;
  /// When each underlying's options were last seen (a quote, trade or volume report
  /// for one of them, or a complete snapshot), and the gaps of more than a minute
  /// between sightings in the last few minutes. Volume is published when it changes,
  /// so minute_volume reads a report a minute or more old as the volume at the
  /// minute's start only when the feed was seen just before that start.
  struct Sightings {
    md::Timestamp last = 0;
    std::deque<std::pair<md::Timestamp, md::Timestamp>> gaps;
  };
  std::map<std::string, Sightings, std::less<>> sightings_;
  bool stopping_ = false;
  TradingStatus trading_status_;
  std::vector<AccountStatus> account_statuses_;
  std::map<std::string, std::shared_ptr<const TradingView>, std::less<>> trading_views_;
  std::map<std::string, std::shared_ptr<const analytics::UnderlyingMetrics>> metrics_;
  // Initialized/recovered by start_trading(), then owned by the caller.
  std::vector<PaperAccount> accounts_;  // the main account first
  std::set<std::string> sandbox_ids_;
  /// Each underlying's first print at or after a date's regular close, and its
  /// last one before it, for the last week of dates.
  std::map<std::pair<std::string, md::Date>, md::UnderlyingQuote> opening_prints_;
  std::map<std::pair<std::string, md::Date>, md::UnderlyingQuote> closing_prints_;
  std::map<std::pair<std::string, md::Date>, md::UnderlyingQuote> before_close_;
  /// Official closes by symbol and date (md::UnderlyingClose), for a week of dates.
  std::map<std::pair<std::string, md::Date>, md::UnderlyingClose> official_closes_;
  CircuitBreakerStatus breaker_;
  bool breaker_dirty_ = false;
  bool breaker_storage_ = false;  // only while the main journal's writer lock is held
  std::vector<trading::Dividend> dividends_;
  std::uint64_t dividends_version_ = 0;
  std::map<std::pair<std::string, md::Date>, OpeningQuotation> opening_quotations_;
  std::vector<trading::CorporateAction> corporate_actions_;
  /// Adjusted series: the standard series' observation each last quoted.
  std::map<std::string, std::uint64_t> equivalent_observations_;
  /// Adjusted series valued by model: the analytics version each was last modelled from.
  std::map<std::string, std::uint64_t> modelled_versions_;
  void check_circuit_breaker(const md::UnderlyingQuote& spot);
  void advance_circuit_breaker(md::Timestamp time);
  void publish_circuit_breaker();
  void load_circuit_breaker();
  bool save_circuit_breaker();  ///< False when the write failed (breaker_.error says why).
  md::Timestamp market_time_ = 0;
  std::map<std::string, md::InstrumentId> instruments_;
  std::map<std::string, std::uint64_t> observations_;
  /// The feed a failover names for each underlying, and the feed of each
  /// contract's latest quote; empty for a single feed.
  std::map<std::string, std::string> feeds_;
  std::map<std::string, std::string> quote_feeds_;
  /// Each underlying's latest md::SnapshotComplete time, from snapshot providers.
  std::map<std::string, md::Timestamp> snapshots_;
  /// The market time each underlying's latest complete snapshot arrived at. It vouches
  /// for that underlying's quotes as of then; another underlying's data cannot refresh them.
  std::map<std::string, md::Timestamp> vouched_at_;

  std::map<std::string, std::uint64_t> analysed_versions_;
  std::uint64_t analysed_dividends_version_ = 0;
  std::map<std::string, std::shared_ptr<const analytics::DiscountCurve>> discount_curves_;
  std::shared_ptr<const analytics::DiscountCurve> discount_curve_;
};

/// Sets the driver options of `options` as driver `driver` ran (see kReplayDriver); a
/// run that recorded no driver is driver 1. Throws std::invalid_argument for a driver
/// this build does not know.
void set_replay_driver(Desk::Options& options, int driver);
/// The driver `options` record: the last one whose option, and every earlier one's, is
/// set; 1 without instant batches.
[[nodiscard]] int replay_driver(const Desk::Options& options);

}  // namespace openport::server
