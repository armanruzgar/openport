#include "openport/providers/failover.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <thread>

#include "openport/providers/factory.hpp"
#include "openport/server/api.hpp"
#include "openport/server/engine.hpp"
#include "support/broker_sink.hpp"

namespace {
using namespace openport;
using namespace std::chrono_literals;
constexpr md::Timestamp kStart = 1790263800000LL * 1'000'000;
constexpr md::Timestamp kSecond = md::kNanosPerSecond;

/// A feed the test drives by hand.
class ManualFeed final : public md::Provider {
 public:
  ManualFeed(std::string name, md::Capabilities capabilities) : name_(std::move(name)), capabilities_(capabilities) {}
  [[nodiscard]] std::string_view name() const noexcept override { return name_; }
  [[nodiscard]] md::Capabilities capabilities() const noexcept override { return capabilities_; }
  [[nodiscard]] bool trade_venues() const noexcept override { return venues; }
  void start(const md::Subscription& requested, md::EventSink& out) override {
    ++starts;
    if (refuse) throw std::runtime_error("refused");
    subscription = requested;
    sink = &out;
  }
  void stop() override { ++stops; }
  void send(md::Event event) const { sink->publish(std::move(event)); }
  md::EventSink* sink = nullptr;
  md::Subscription subscription;
  int starts = 0, stops = 0;
  bool refuse = false;
  bool venues = false;

 private:
  std::string name_;
  md::Capabilities capabilities_;
};

md::Capabilities snapshots(std::chrono::seconds poll, std::chrono::seconds delay = 0s) {
  md::Capabilities capabilities;
  capabilities.poll_interval = poll;
  capabilities.delay = delay;
  return capabilities;
}

md::OptionContract contract(std::string_view osi) { return *md::parse_osi(osi); }
const auto kA = contract("SPXW  261005C07410000");
const auto kB = contract("SPXW  261005P07400000");
const auto kC = contract("SPXW  261016C07500000");

struct Failover : testing::Test {
  void SetUp() override {
    auto first = std::make_unique<ManualFeed>("tradier", snapshots(2s));
    auto second = std::make_unique<ManualFeed>("cboe", snapshots(15s, 900s));
    primary = first.get();
    backup = second.get();
    provider = std::make_unique<providers::FailoverProvider>(std::move(first), std::move(second),
        providers::FailoverProvider::Options{30s, [this] { return now; }, false});
    provider->start({{"SPX", "SPY"}}, sink);
  }
  void TearDown() override { provider->stop(); }
  void at(md::Timestamp seconds) {
    now = kStart + seconds * kSecond;
    provider->tick();
  }
  md::ProviderStatus status(md::FeedState state, std::string underlying = "SPX", std::string message = "ok") const {
    return {now, state, std::move(message), std::move(underlying)};
  }
  /// The primary's first complete SPX snapshot: A and C priced.
  void primary_snapshot() {
    primary->send(md::ContractDefinition{7, kA});
    primary->send(md::ContractDefinition{8, kC});
    primary->send(md::OptionQuote{7, kStart, 31.1, 31.6, 12, 30});
    primary->send(md::OptionQuote{8, kStart, 5.0, 5.4, 3, 3});
    primary->send(md::SnapshotComplete{"SPX", kStart});
    primary->send(status(md::FeedState::Live));
  }
  md::Timestamp now = kStart;
  test::BrokerSink sink;
  ManualFeed* primary = nullptr;
  ManualFeed* backup = nullptr;
  std::unique_ptr<providers::FailoverProvider> provider;
};

TEST_F(Failover, NamesBothFeedsAndPassesThePrimaryOnUntilItFails) {
  EXPECT_EQ(provider->name(), "tradier+cboe");
  EXPECT_EQ(primary->starts, 1);
  EXPECT_EQ(backup->starts, 0);  // started only when needed
  primary_snapshot();
  const auto definitions = sink.all<md::ContractDefinition>();
  ASSERT_EQ(definitions.size(), 2u);
  EXPECT_EQ(definitions[0].id, 0u);  // remapped into the shared id space
  EXPECT_EQ(definitions[1].id, 1u);
  EXPECT_EQ(sink.all<md::OptionQuote>().at(0).id, 0u);
  const auto statuses = sink.all<md::ProviderStatus>();
  ASSERT_EQ(statuses.size(), 1u);
  EXPECT_EQ(statuses[0].state, md::FeedState::Live);
  EXPECT_EQ(statuses[0].feed, "tradier");
  const auto capabilities = provider->capabilities();
  EXPECT_TRUE(capabilities.realtime_plan_dependent);
  EXPECT_EQ(capabilities.poll_interval, 15s);
  EXPECT_EQ(capabilities.delay, 0s);
}

TEST_F(Failover, AnErrorLastingTheThresholdSwitchesThatUnderlyingToTheBackup) {
  primary_snapshot();
  at(10);
  primary->send(status(md::FeedState::Error, "SPX", "HTTP 503"));
  at(39);
  EXPECT_FALSE(provider->on_backup("SPX"));
  EXPECT_EQ(backup->starts, 0);
  sink.events.clear();
  at(40);
  EXPECT_TRUE(provider->on_backup("SPX"));
  EXPECT_FALSE(provider->on_backup("SPY"));
  EXPECT_EQ(backup->starts, 1);
  const auto switched = sink.all<md::ProviderStatus>();
  ASSERT_EQ(switched.size(), 1u);
  EXPECT_EQ(switched[0].state, md::FeedState::Connecting);
  EXPECT_EQ(switched[0].feed, "cboe");
  EXPECT_EQ(switched[0].message, "fallback cboe: connecting; primary tradier error");
  // Until the backup vouches for its chain, the primary's aging quotes stay.
  EXPECT_TRUE(sink.all<md::OptionQuote>().empty());
  EXPECT_EQ(provider->capabilities().delay, 900s);

  // The backup knows A and B, not C. Its ids differ and map by OSI symbol.
  sink.events.clear();
  backup->send(md::ContractDefinition{0, kB});
  backup->send(md::ContractDefinition{1, kA});
  backup->send(md::OptionQuote{0, kStart - 900 * kSecond, 2.0, 2.2, 5, 5});
  backup->send(md::OptionQuote{1, kStart - 900 * kSecond, 30.9, 31.4, 10, 10});
  primary->send(md::OptionQuote{7, kStart + 45 * kSecond, 1, 2, 1, 1});  // muted while on the backup
  backup->send(md::SnapshotComplete{"SPX", kStart - 900 * kSecond});
  backup->send(status(md::FeedState::Delayed, "SPX", "Cboe: 15-minute delayed"));
  ASSERT_EQ(sink.all<md::ContractDefinition>().size(), 1u);
  EXPECT_EQ(sink.all<md::ContractDefinition>()[0].id, 2u);  // B is new
  const auto quotes = sink.all<md::OptionQuote>();
  ASSERT_EQ(quotes.size(), 3u);
  EXPECT_EQ(quotes[0].id, 2u);
  EXPECT_EQ(quotes[1].id, 0u);
  EXPECT_DOUBLE_EQ(quotes[1].bid, 30.9);
  EXPECT_EQ(quotes[1].ts, kStart - 900 * kSecond);  // the backup's own market time
  // C, which the backup does not price, is cleared before its snapshot vouches for the chain.
  EXPECT_EQ(quotes[2].id, 1u);
  EXPECT_EQ(quotes[2].ts, 0);
  EXPECT_EQ(quotes[2].bid, 0);
  EXPECT_TRUE(std::holds_alternative<md::OptionQuote>(sink.events[sink.events.size() - 3]));
  EXPECT_TRUE(std::holds_alternative<md::SnapshotComplete>(sink.events[sink.events.size() - 2]));
  const auto healthy = sink.all<md::ProviderStatus>().back();
  EXPECT_EQ(healthy.state, md::FeedState::Delayed);  // backup data is never reported Live
  EXPECT_EQ(healthy.feed, "cboe");
  EXPECT_NE(healthy.message.find("fallback cboe: Cboe: 15-minute delayed"), std::string::npos);
}

TEST_F(Failover, ARecoveredPrimaryTakesBackWithItsLatestValues) {
  primary_snapshot();
  primary->send(status(md::FeedState::Error));
  at(31);
  ASSERT_TRUE(provider->on_backup("SPX"));
  backup->send(md::ContractDefinition{0, kB});
  backup->send(md::OptionQuote{0, kStart, 2.0, 2.2, 5, 5});
  backup->send(md::SnapshotComplete{"SPX", kStart});
  backup->send(status(md::FeedState::Delayed));
  // The primary still polls in the background; its values are kept, not forwarded.
  sink.events.clear();
  now = kStart + 50 * kSecond;
  primary->send(md::OptionQuote{7, kStart + 49 * kSecond, 31.0, 31.5, 9, 9});
  EXPECT_TRUE(sink.events.empty());
  primary->send(md::SnapshotComplete{"SPX", kStart + 49 * kSecond});
  primary->send(status(md::FeedState::Live, "SPX", "Tradier: real-time options"));
  // Healthy once is not enough: it must stay fresh for the threshold.
  EXPECT_TRUE(provider->on_backup("SPX"));
  EXPECT_TRUE(sink.events.empty());
  at(79);
  EXPECT_TRUE(provider->on_backup("SPX"));
  now = kStart + 80 * kSecond;
  primary->send(md::OptionQuote{7, kStart + 79 * kSecond, 31.0, 31.5, 9, 9});
  primary->send(md::SnapshotComplete{"SPX", kStart + 79 * kSecond});
  EXPECT_FALSE(provider->on_backup("SPX"));
  ASSERT_FALSE(sink.events.empty());
  const auto& first = std::get<md::ProviderStatus>(sink.events[0]);
  EXPECT_EQ(first.state, md::FeedState::Live);
  EXPECT_EQ(first.feed, "tradier");
  EXPECT_EQ(first.message, "tradier recovered; Tradier: real-time options");
  const auto quotes = sink.all<md::OptionQuote>();
  ASSERT_EQ(quotes.size(), 3u);
  EXPECT_EQ(quotes[0].id, 0u);
  EXPECT_DOUBLE_EQ(quotes[0].bid, 31.0);
  EXPECT_EQ(quotes[1].id, 1u);  // C's last primary quote is offered again
  // B, priced only by the backup, is cleared by the primary's complete snapshot.
  EXPECT_EQ(quotes[2].id, 2u);
  EXPECT_EQ(quotes[2].ask, 0);
  EXPECT_EQ(quotes[2].ts, 0);
  EXPECT_TRUE(std::holds_alternative<md::SnapshotComplete>(sink.events.back()));
  EXPECT_EQ(provider->capabilities().delay, 0s);
}

TEST_F(Failover, AMutedFeedsVolumeAndClosesArriveWhenItTakesOver) {
  const auto spy = contract("SPY   261016C00600000");
  primary_snapshot();
  primary->send(status(md::FeedState::Live, "SPY"));
  primary->send(md::OptionVolume{7, kStart, 100});
  primary->send(status(md::FeedState::Error));
  at(31);
  ASSERT_TRUE(provider->on_backup("SPX"));
  // The backup prices A for SPX, and SPY, which stays on the primary: SPY's volume and
  // official close are muted.
  backup->send(md::ContractDefinition{0, kA});
  backup->send(md::ContractDefinition{1, spy});
  backup->send(md::OptionQuote{0, kStart, 30.9, 31.4, 10, 10});
  backup->send(md::OptionVolume{0, kStart, 90});
  backup->send(md::OptionQuote{1, kStart, 4.0, 4.2, 5, 5});
  backup->send(md::OptionVolume{1, kStart, 3000});
  backup->send(md::UnderlyingClose{"SPY", kStart, {2026, 9, 23}, 600.5});
  backup->send(md::SnapshotComplete{"SPX", kStart});
  backup->send(status(md::FeedState::Delayed));
  backup->send(status(md::FeedState::Delayed, "SPY"));
  EXPECT_TRUE(sink.all<md::UnderlyingClose>().empty());
  // The primary recovers. While muted, its count for A moves on to 500.
  now = kStart + 50 * kSecond;
  primary->send(status(md::FeedState::Live, "SPY"));
  primary->send(md::OptionQuote{7, kStart + 49 * kSecond, 31.0, 31.5, 9, 9});
  primary->send(md::OptionVolume{7, kStart + 49 * kSecond, 500});
  primary->send(md::SnapshotComplete{"SPX", kStart + 49 * kSecond});
  primary->send(status(md::FeedState::Live));
  sink.events.clear();
  now = kStart + 80 * kSecond;
  primary->send(status(md::FeedState::Live, "SPY"));
  primary->send(md::OptionQuote{7, kStart + 79 * kSecond, 31.0, 31.5, 9, 9});
  primary->send(md::SnapshotComplete{"SPX", kStart + 79 * kSecond});
  ASSERT_FALSE(provider->on_backup("SPX"));
  // Back on the primary, A shows the primary's count, not the backup's 90.
  auto volumes = sink.all<md::OptionVolume>();
  ASSERT_EQ(volumes.size(), 1u);
  EXPECT_EQ(volumes[0].id, 0u);
  EXPECT_EQ(volumes[0].contracts, 500);
  EXPECT_EQ(volumes[0].ts, kStart + 49 * kSecond);
  // SPY fails over too: its count and the close the backup sent while muted come with it.
  now = kStart + 90 * kSecond;
  primary->send(md::SnapshotComplete{"SPX", kStart + 89 * kSecond});
  primary->send(status(md::FeedState::Error, "SPY", "HTTP 503"));
  sink.events.clear();
  at(120);
  ASSERT_TRUE(provider->on_backup("SPY"));
  EXPECT_FALSE(provider->on_backup("SPX"));
  volumes = sink.all<md::OptionVolume>();
  ASSERT_EQ(volumes.size(), 1u);
  EXPECT_EQ(volumes[0].id, 2u);
  EXPECT_EQ(volumes[0].contracts, 3000);
  const auto closes = sink.all<md::UnderlyingClose>();
  ASSERT_EQ(closes.size(), 1u);
  EXPECT_EQ(closes[0].symbol, "SPY");
  EXPECT_EQ(closes[0].price, 600.5);
}

TEST_F(Failover, AStaleLabelledPrimaryWhoseSnapshotsAdvanceKeepsItsUnderlyings) {
  // As Schwab without isDelayed or IBKR's Z/Y fields: fresh data, timing unconfirmed.
  for (md::Timestamp t = 0; t <= 200; t += 5) {
    now = kStart + t * kSecond;
    primary->send(md::SnapshotComplete{"SPX", kStart + t * kSecond});
    primary->send(status(md::FeedState::Stale, "SPX", "Schwab: timing unconfirmed"));
    primary->send(status(md::FeedState::Live, "SPY"));
    at(t);
  }
  EXPECT_FALSE(provider->on_backup("SPX"));
  EXPECT_EQ(backup->starts, 0);
  const auto label = sink.all<md::ProviderStatus>().back();
  EXPECT_EQ(sink.all<md::ProviderStatus>().front().state, md::FeedState::Stale);  // the true label passes on
  EXPECT_EQ(label.feed, "tradier");

  // A snapshot that repeats its market time proves nothing: silence, then a switch.
  for (md::Timestamp t = 205; t <= 290; t += 5) {
    now = kStart + t * kSecond;
    primary->send(md::SnapshotComplete{"SPX", kStart + 200 * kSecond});
    primary->send(status(md::FeedState::Stale, "SPX", "Schwab: timing unconfirmed"));
    primary->send(status(md::FeedState::Live, "SPY"));
    at(t);
    EXPECT_EQ(provider->on_backup("SPX"), t >= 290) << t;
  }
  EXPECT_FALSE(provider->on_backup("SPY"));

  // Recovery uses the same test: advancing snapshots for the threshold, label and all.
  for (md::Timestamp t = 295; t <= 325; t += 5) {
    now = kStart + t * kSecond;
    primary->send(md::SnapshotComplete{"SPX", kStart + t * kSecond});
    primary->send(status(md::FeedState::Stale, "SPX", "Schwab: timing unconfirmed"));
    EXPECT_EQ(provider->on_backup("SPX"), t < 325) << t;
  }
  const auto back = sink.all<md::ProviderStatus>().back();
  EXPECT_EQ(back.state, md::FeedState::Stale);
  EXPECT_EQ(back.feed, "tradier");
}

TEST_F(Failover, AFlappingPrimaryStaysOnTheBackupUntilItHoldsSteady) {
  primary_snapshot();
  primary->send(status(md::FeedState::Error));
  at(30);
  ASSERT_TRUE(provider->on_backup("SPX"));
  for (md::Timestamp t = 35; t <= 120; t += 5) {
    now = kStart + t * kSecond;
    primary->send(status(t % 10 == 5 ? md::FeedState::Live : md::FeedState::Error));
    at(t);
    EXPECT_TRUE(provider->on_backup("SPX")) << t;
  }
  now = kStart + 130 * kSecond;
  primary->send(status(md::FeedState::Live));
  at(159);
  EXPECT_TRUE(provider->on_backup("SPX"));
  at(160);
  EXPECT_FALSE(provider->on_backup("SPX"));
  EXPECT_EQ(sink.all<md::ProviderStatus>().back().feed, "tradier");
}

// The wait for a steady primary protects a working backup. A backup that fails left the
// underlying without data although the primary had it.
TEST_F(Failover, AFailedBackupIsLeftAtThePrimarysFirstFreshUpdate) {
  primary_snapshot();
  primary->send(status(md::FeedState::Error));
  at(30);
  ASSERT_TRUE(provider->on_backup("SPX"));
  backup->send(status(md::FeedState::Error, "SPX", "cboe SPX: HTTP 403"));
  at(60);
  EXPECT_TRUE(provider->on_backup("SPX")) << "neither feed works";
  sink.events.clear();
  now += kSecond;
  primary->send(md::OptionQuote{7, now, 32.1, 32.6, 12, 30});
  primary->send(md::SnapshotComplete{"SPX", now});
  primary->send(status(md::FeedState::Live));
  ASSERT_FALSE(provider->on_backup("SPX")) << "at once, not after --fallback-seconds";
  EXPECT_EQ(sink.all<md::ProviderStatus>().back().feed, "tradier");
  ASSERT_FALSE(sink.all<md::OptionQuote>().empty());
  EXPECT_DOUBLE_EQ(sink.all<md::OptionQuote>()[0].bid, 32.1);
  // The other order: the primary is back but not yet steady when the backup fails.
  primary->send(status(md::FeedState::Error));
  backup->send(status(md::FeedState::Delayed));
  at(91);
  ASSERT_TRUE(provider->on_backup("SPX"));
  at(100);
  primary->send(md::SnapshotComplete{"SPX", now});
  primary->send(status(md::FeedState::Live));
  EXPECT_TRUE(provider->on_backup("SPX")) << "a working backup is kept until the primary is steady";
  at(101);
  backup->send(status(md::FeedState::Error, "SPX", "cboe SPX: HTTP 403"));
  EXPECT_FALSE(provider->on_backup("SPX"));
}

TEST_F(Failover, NoUnderlyingMovesOntoABackupThatCouldNotStart) {
  backup->refuse = true;
  primary_snapshot();
  primary->send(status(md::FeedState::Live, "SPY"));
  primary->send(status(md::FeedState::Error, "SPX", "HTTP 503"));
  sink.events.clear();
  at(30);
  EXPECT_EQ(backup->starts, 1);
  EXPECT_FALSE(provider->on_backup("SPX"));  // handed back: a dead backup supplies nothing
  const auto held = sink.all<md::ProviderStatus>().back();
  EXPECT_EQ(held.state, md::FeedState::Error);
  EXPECT_EQ(held.feed, "tradier");
  EXPECT_EQ(held.message, "HTTP 503; fallback cboe unavailable: could not start");

  sink.events.clear();
  now = kStart + 40 * kSecond;
  primary->send(status(md::FeedState::Error, "SPY", "HTTP 503"));
  at(70);
  EXPECT_FALSE(provider->on_backup("SPY"));
  EXPECT_EQ(backup->starts, 1);
  const auto statuses = sink.all<md::ProviderStatus>();
  ASSERT_EQ(statuses.size(), 2u);  // the primary's word, then why it stays
  EXPECT_EQ(statuses[1].underlying, "SPY");
  EXPECT_EQ(statuses[1].message, "HTTP 503; fallback cboe unavailable: could not start");
  at(80);
  EXPECT_EQ(sink.all<md::ProviderStatus>().size(), 2u);  // said once
}

TEST_F(Failover, NoUnderlyingMovesOntoABackupInError) {
  primary_snapshot();
  primary->send(status(md::FeedState::Live, "SPY"));
  primary->send(status(md::FeedState::Error, "SPX"));
  at(30);
  ASSERT_TRUE(provider->on_backup("SPX"));
  backup->send(md::ProviderStatus{now, md::FeedState::Error, "cboe: HTTP 500", ""});
  primary->send(status(md::FeedState::Error, "SPY", "HTTP 503"));
  at(60);
  EXPECT_FALSE(provider->on_backup("SPY"));
  const auto held = sink.all<md::ProviderStatus>().back();
  EXPECT_EQ(held.underlying, "SPY");
  EXPECT_EQ(held.message, "HTTP 503; fallback cboe unavailable: cboe: HTTP 500");
  // Once the backup recovers, the overdue underlying moves.
  backup->send(md::ProviderStatus{now, md::FeedState::Delayed, "cboe: delayed", ""});
  at(61);
  EXPECT_TRUE(provider->on_backup("SPY"));
}

TEST_F(Failover, SilenceCountsAsFailureAfterTheEnginesStaleWindow) {
  // No word from the primary: stale after max(3 x 2 s, 60 s), then 30 s more.
  at(89);
  EXPECT_FALSE(provider->on_backup("SPX"));
  at(90);
  EXPECT_TRUE(provider->on_backup("SPX"));
  EXPECT_TRUE(provider->on_backup("SPY"));
  EXPECT_EQ(backup->starts, 1);
  EXPECT_EQ(backup->subscription.underlyings, (std::vector<std::string>{"SPX", "SPY"}));
}

TEST_F(Failover, UnderlyingsFailOverIndependently) {
  primary_snapshot();
  primary->send(status(md::FeedState::Live, "SPY"));
  at(20);
  primary->send(status(md::FeedState::Error, "SPX"));
  primary->send(status(md::FeedState::Live, "SPY"));
  at(50);
  primary->send(status(md::FeedState::Live, "SPY"));
  EXPECT_TRUE(provider->on_backup("SPX"));
  EXPECT_FALSE(provider->on_backup("SPY"));
  sink.events.clear();
  primary->send(md::UnderlyingQuote{"SPY", kStart, 600, 600.1, 0});
  backup->send(md::UnderlyingQuote{"SPY", kStart, 599, 599.1, 0});
  backup->send(md::UnderlyingQuote{"SPX", kStart, 7400, 7401, 0});
  primary->send(md::UnderlyingQuote{"SPX", kStart, 7405, 7406, 0});
  const auto spots = sink.all<md::UnderlyingQuote>();
  ASSERT_EQ(spots.size(), 2u);
  EXPECT_EQ(spots[0].bid, 600);
  EXPECT_EQ(spots[1].bid, 7400);
}

TEST_F(Failover, AProviderWideErrorAppliesToEveryUnderlying) {
  primary_snapshot();
  primary->send(md::ProviderStatus{now, md::FeedState::Error, "tradier: token rejected", ""});
  at(30);
  EXPECT_TRUE(provider->on_backup("SPX"));
  EXPECT_TRUE(provider->on_backup("SPY"));
}

// A recording header is chosen from the wrapper, so it must admit either feed's venues.
TEST(FailoverVenues, EitherFeedsTradeVenuesReachTheRecordingHeaderAndTheTrade) {
  for (const bool primary_venues : {false, true}) {
    auto first = std::make_unique<ManualFeed>("tradier", snapshots(2s));
    auto second = std::make_unique<ManualFeed>("databento", snapshots(0s));
    first->venues = primary_venues;
    second->venues = !primary_venues;
    auto* primary = first.get();
    providers::FailoverProvider provider(std::move(first), std::move(second), {30s, [] { return kStart; }, false});
    EXPECT_TRUE(provider.trade_venues()) << primary_venues;
    test::BrokerSink sink;
    provider.start({{"SPX"}}, sink);
    primary->send(md::ContractDefinition{9, kA});
    primary->send(md::OptionTrade{9, kStart, 2, 1, 4});
    ASSERT_EQ(sink.all<md::OptionTrade>().size(), 1u);
    EXPECT_EQ(sink.all<md::OptionTrade>()[0].id, 0u);
    EXPECT_EQ(sink.all<md::OptionTrade>()[0].venue, 4);
    provider.stop();
  }
  providers::FailoverProvider plain(std::make_unique<ManualFeed>("tradier", snapshots(2s)),
                                    std::make_unique<ManualFeed>("cboe", snapshots(15s, 900s)),
                                    {30s, [] { return kStart; }, false});
  EXPECT_FALSE(plain.trade_venues());
}

TEST(FailoverStreaming, AStreamThatProvesItselfWithQuotesIsCreditedLikeTheEngineWould) {
  md::Timestamp now = kStart;
  auto first = std::make_unique<ManualFeed>("databento", snapshots(0s));
  auto* primary = first.get();
  providers::FailoverProvider provider(std::move(first), std::make_unique<ManualFeed>("cboe", snapshots(15s, 900s)),
                                       {30s, [&] { return now; }, false});
  test::BrokerSink sink;
  provider.start({{"SPX"}}, sink);
  primary->send(md::ContractDefinition{3, kA});
  primary->send(md::OptionQuote{3, kStart, 1, 2, 3, 4});
  const auto statuses = sink.all<md::ProviderStatus>();
  ASSERT_EQ(statuses.size(), 1u);
  EXPECT_EQ(statuses[0].state, md::FeedState::Live);
  EXPECT_EQ(statuses[0].feed, "databento");
  now += 80 * kSecond;
  provider.tick();
  EXPECT_FALSE(provider.on_backup("SPX"));
  now += 10 * kSecond;
  provider.tick();
  EXPECT_TRUE(provider.on_backup("SPX"));
  provider.stop();
  EXPECT_EQ(sink.all<md::ProviderStatus>().back().state, md::FeedState::Stopped);
  // Nothing passes after stop.
  const auto count = sink.events.size();
  primary->send(md::OptionQuote{3, kStart, 1, 2, 3, 4});
  EXPECT_EQ(sink.events.size(), count);
}

TEST(FailoverEngine, StatusNamesTheFallbackAndEachUnderlyingsFeed) {
  std::atomic<md::Timestamp> now{kStart};
  auto first = std::make_unique<ManualFeed>("tradier", snapshots(2s));
  auto second = std::make_unique<ManualFeed>("cboe", snapshots(15s, 900s));
  auto* primary = first.get();
  auto* backup = second.get();
  providers::FailoverProvider provider(std::move(first), std::move(second), {30s, [&] { return now.load(); }, false});
  server::Engine::Options options;
  options.clock = [&] { return now.load(); };
  server::Engine engine(provider, {{"SPX", "SPY"}}, options);
  engine.start();
  const auto eventually = [](auto predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    while (!predicate()) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  };
  primary->send(md::ProviderStatus{now, md::FeedState::Live, "Tradier: real-time options", "SPX"});
  primary->send(md::ProviderStatus{now, md::FeedState::Live, "Tradier: real-time options", "SPY"});
  primary->send(md::ProviderStatus{now, md::FeedState::Error, "tradier SPX: HTTP 503", "SPX"});
  now += 30 * kSecond;
  provider.tick();
  backup->send(md::ProviderStatus{now, md::FeedState::Delayed, "Cboe: delayed", "SPX"});
  ASSERT_TRUE(eventually([&] { return engine.status().underlyings.at("SPX").state == md::FeedState::Delayed; }));
  const auto json = nlohmann::json::parse(server::handle_api({"GET", "/api/status"}, engine).body);
  EXPECT_EQ(json["provider"]["name"], "tradier+cboe");
  EXPECT_EQ(json["provider"]["fallback"], (nlohmann::json{{"primary", "tradier"}, {"backup", "cboe"}, {"after_seconds", 30}}));
  EXPECT_EQ(json["provider"]["delay_seconds"], 900);
  EXPECT_EQ(json["underlyings"][0]["symbol"], "SPX");
  EXPECT_EQ(json["underlyings"][0]["feed"], "cboe");
  EXPECT_EQ(json["underlyings"][0]["fallback"], true);
  EXPECT_EQ(json["underlyings"][0]["state"], "delayed");
  EXPECT_EQ(json["underlyings"][0]["message"], "fallback cboe: Cboe: delayed; primary tradier error");
  EXPECT_EQ(json["underlyings"][1]["feed"], "tradier");
  EXPECT_EQ(json["underlyings"][1]["fallback"], false);
  engine.stop();
}

TEST(FailoverFactory, RejectsSimulatedOrIdenticalFeeds) {
  EXPECT_THROW((void)providers::make_failover_provider({"cboe", "", {}}, {"cboe", "", {}}, 30s), std::invalid_argument);
  EXPECT_THROW((void)providers::make_failover_provider({"cboe", "", {}}, {"demo", "", {}}, 30s), std::invalid_argument);
  EXPECT_THROW((void)providers::make_failover_provider({"replay", "", {}}, {"cboe", "", {}}, 30s), std::invalid_argument);
  EXPECT_THROW((void)providers::make_failover_provider({"cboe", "", {}}, {"nope", "", {}}, 30s), std::invalid_argument);
  EXPECT_THROW((void)providers::make_failover_provider({"massive", "key", {}}, {"cboe", "", {}}, 0s), std::invalid_argument);
  const auto provider = providers::make_failover_provider({"massive", "key", {}}, {"cboe", "", {{"poll_seconds", "20"}}}, 45s);
  EXPECT_EQ(provider->name(), "massive+cboe");
  const auto* failover = dynamic_cast<const providers::FailoverProvider*>(provider.get());
  ASSERT_NE(failover, nullptr);
  EXPECT_EQ(failover->after(), 45s);
  EXPECT_EQ(failover->backup_name(), "cboe");
}
}  // namespace
