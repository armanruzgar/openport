#include "support/contract_capture.hpp"
#include "openport/server/api.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <atomic>
#include <future>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <thread>
#include <optional>

#include "openport/analytics/chain_analytics.hpp"
#include "openport/analytics/svi.hpp"
#include "openport/net/http.hpp"
#include "openport/server/web_server.hpp"
#include "support/american_chain.hpp"
#include "support/recording.hpp"
#include "support/synthetic_chain.hpp"

namespace {

using namespace openport;
using nlohmann::json;

/// Serves analytics computed once from the synthetic chain.
class StubSource final : public server::MetricsSource {
 public:
  explicit StubSource(analytics::UnderlyingMetrics metrics)
      : metrics_(std::make_shared<const analytics::UnderlyingMetrics>(std::move(metrics))) {}

  StubSource() {
    test::SyntheticChain chain;
    metrics_ = std::make_shared<const analytics::UnderlyingMetrics>(
        analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of));
    status_.provider = "cboe";
    status_.capabilities.delay = std::chrono::seconds(900);
    status_.feed_state = md::FeedState::Delayed;
    status_.feed_message = "cboe SPX: 82 options";
  }

  std::vector<std::string> symbols() const override { return {metrics_->symbol}; }
  std::shared_ptr<const analytics::UnderlyingMetrics> metrics(
      const std::string& symbol) const override {
    return symbol == metrics_->symbol ? metrics_ : nullptr;
  }
  server::EngineStatus status() const override { return status_; }

 private:
  std::shared_ptr<const analytics::UnderlyingMetrics> metrics_;
  server::EngineStatus status_;
};

json get(const server::MetricsSource& source, const std::string& target, int expected_status = 200) {
  const server::ApiResponse response = server::handle_api({"GET", target}, source);
  EXPECT_EQ(response.status, expected_status) << target << " -> " << response.body;
  return json::parse(response.body);
}

/// Price history only, as before the first analysis has run.
class CandleSource final : public server::MetricsSource {
 public:
  std::vector<std::string> symbols() const override { return {"SPX"}; }
  std::shared_ptr<const analytics::UnderlyingMetrics> metrics(const std::string&) const override {
    return nullptr;
  }
  server::EngineStatus status() const override { return {}; }
  const server::CandleStore* candles() const override { return &store; }
  server::CandleStore store;
};

TEST(Api, CandlesServeStoredBarsBeforeTheFirstAnalysis) {
  CandleSource source;
  const auto open = md::new_york_to_utc({2026, 9, 22}, 9, 30);
  source.store.merge_minutes("SPX", {{open, 7770.81, 7773.58, 7769.6, 7772.65},
                                     {open + md::kNanosPerMinute, 7772.94, 7779.88, 7772.9, 7779.15}});
  auto body = get(source, "/api/underlyings/SPX/candles?interval=1m");
  EXPECT_EQ(body["symbol"], "SPX");
  EXPECT_EQ(body["interval"], "1m");
  ASSERT_EQ(body["bars"].size(), 2u);
  EXPECT_EQ(body["bars"][0], (json{{"t", open / md::kNanosPerSecond}, {"o", 7770.81}, {"h", 7773.58},
                                   {"l", 7769.6}, {"c", 7772.65}}));
  body = get(source, "/api/underlyings/SPX/candles?limit=1");
  EXPECT_EQ(body["interval"], "5m");
  ASSERT_EQ(body["bars"].size(), 1u);
  EXPECT_EQ(body["bars"][0]["o"], 7770.81);
  EXPECT_EQ(body["bars"][0]["h"], 7779.88);
  EXPECT_EQ(body["bars"][0]["c"], 7779.15);
  get(source, "/api/underlyings/SPX/candles?interval=2m", 400);
  get(source, "/api/underlyings/SPX/candles?limit=0", 400);
  get(source, "/api/underlyings/SPX/candles?limit=5001", 400);
  EXPECT_EQ(get(source, "/api/underlyings/QQQ/candles", 404)["error"]["code"], "UNKNOWN_UNDERLYING");
  // A carried underlying without a snapshot yet is not missing: it asks for a retry.
  const auto waiting = server::handle_api({"GET", "/api/underlyings/SPX/summary"}, source);
  EXPECT_EQ(waiting.status, 503) << waiting.body;
  EXPECT_EQ(waiting.retry_after, server::kNotReadyRetrySeconds);
  EXPECT_EQ(json::parse(waiting.body)["error"]["code"], "NOT_READY");
  // A source without a store has no bars.
  StubSource plain;
  EXPECT_TRUE(get(plain, "/api/underlyings/SPX/candles?interval=1d")["bars"].empty());
}

TEST(Api, StatusDescribesProviderFeedAndUnderlyings) {
  StubSource source;
  const json status = get(source, "/api/status");
  EXPECT_EQ(status["provider"]["name"], "cboe");
  EXPECT_EQ(status["provider"]["delay_seconds"], 900);
  // Cboe publishes only the close outside the session.
  EXPECT_EQ(status["provider"]["extended_hours_prints"], false);
  EXPECT_EQ(status["feed"]["state"], "delayed");
  ASSERT_EQ(status["underlyings"].size(), 1u);
  EXPECT_EQ(status["underlyings"][0]["symbol"], "SPX");
  EXPECT_DOUBLE_EQ(status["underlyings"][0]["spot"].get<double>(), 5000.0);
}

TEST(Api, StatusIncludesRunningVersionBeforeMarketDataArrives) {
  CandleSource source;
  EXPECT_EQ(get(source, "/api/status")["version"], OPENPORT_VERSION);
  const auto build = get(source, "/api/status")["build"];
  ASSERT_EQ(build.size(), 3u);
  for (const auto* key : {"revision", "compiler", "platform"}) {
    ASSERT_TRUE(build[key].is_string());
    EXPECT_FALSE(build[key].get<std::string>().empty());
  }
}

// A replay's clock is 0 until its first event: that is no session in 1970.
TEST(Api, StatusBeforeAReplaysFirstEventHasNoNextOpen) {
  class Waiting final : public server::MetricsSource {
   public:
    std::vector<std::string> symbols() const override { return {}; }
    std::shared_ptr<const analytics::UnderlyingMetrics> metrics(const std::string&) const override { return nullptr; }
    server::EngineStatus status() const override { return {}; }
    md::Timestamp wall_time() const override { return 0; }
  } source;
  for (const auto& market : {get(source, "/api/status")["market"], json::parse(server::tick_message(source))["market"]}) {
    EXPECT_FALSE(market["open"].get<bool>());
    EXPECT_TRUE(market["next_open"].is_null()) << market;
    EXPECT_EQ(market["note"].get<std::string>(), "no market time yet");
  }
}

TEST(Api, TradableUnderlyingFlagUsesContractsAndIsIncludedInTicks) {
  test::SyntheticChain chain;
  auto m = analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of);
  StubSource european(m);
  EXPECT_TRUE(get(european, "/api/status")["underlyings"][0]["has_tradable_contracts"].get<bool>());
  EXPECT_TRUE(json::parse(server::tick_message(european))["underlyings"][0]["has_tradable_contracts"].get<bool>());
  for (auto& slice : m.slices) {
    slice.style = pricing::ExerciseStyle::American;
    for (auto& row : slice.strikes) {
      row.call.contract.style = pricing::ExerciseStyle::American;
      row.put.contract.style = pricing::ExerciseStyle::American;
    }
  }
  StubSource american(m);
  EXPECT_FALSE(get(american, "/api/status")["underlyings"][0]["has_tradable_contracts"].get<bool>());
  EXPECT_FALSE(json::parse(server::tick_message(american))["underlyings"][0]["has_tradable_contracts"].get<bool>());
  m.slices.clear();
  StubSource empty(m);
  EXPECT_FALSE(get(empty, "/api/status")["underlyings"][0]["has_tradable_contracts"].get<bool>());
}

TEST(Api, SummaryListsExpiriesWithSettlementInTheirIds) {
  StubSource source;
  const json summary = get(source, "/api/underlyings/SPX/summary");
  ASSERT_EQ(summary["expiries"].size(), 1u);
  const json& expiry = summary["expiries"][0];
  EXPECT_EQ(expiry["id"], "2026-10-22PM");
  EXPECT_EQ(expiry["settlement"], "PM");
  EXPECT_EQ(expiry["strikes"], 41);
  EXPECT_EQ(expiry["dividends"], json::array());
  EXPECT_NEAR(expiry["rate"].get<double>(), test::SyntheticChain::kRate, 1e-3);
  EXPECT_TRUE(summary["exposure"]["gamma_flip"].is_number());
}

TEST(Api, SummaryAndChainReportTheCashAmountsUsedWithoutRounding) {
  analytics::ChainBook book;
  md::InstrumentId id = 0;
  const auto as_of = md::new_york_to_utc({2026, 9, 22}, 16, 0);
  test::add_american_expiry(book, as_of, {2027, 9, 22}, id, 100, 90, 2.5, 9, 101);
  analytics::AnalyticsOptions options;
  options.dividends = {{{2027, 2, 2}, .5}, {{2026, 11, 2}, 1.234567}};
  const auto& underlying = book.underlyings().at("SPY");
  StubSource source(analytics::analyze(underlying, book, as_of, options));
  const auto summary = get(source, "/api/underlyings/SPY/summary");
  const auto expiry = summary["expiries"][0];
  const auto chain = get(source, "/api/underlyings/SPY/chain?expiry=" + expiry["id"].get<std::string>());
  const json expected = json::array({{{"ex_date", "2026-11-02"}, {"amount", 1.234567}},
                                      {{"ex_date", "2027-02-02"}, {"amount", .5}}});
  EXPECT_EQ(expiry["dividends"], expected);
  EXPECT_EQ(chain["expiry"]["dividends"], expected);
  options.deamericanize = false;
  StubSource raw(analytics::analyze(underlying, book, as_of, options));
  EXPECT_EQ(get(raw, "/api/underlyings/SPY/summary")["expiries"][0]["dividends"], json::array());
}

TEST(Api, ExpiriesReportContractLastTradeAndFiveMinuteAutoClose) {
  for (const auto date : {md::Date{2026, 9, 22}, md::Date{2026, 11, 27}}) {
    for (const auto root : {"SPXW", "SPX", "SPY", "QQQ", "IWM", "DIA"}) {
      SCOPED_TRACE(root);
      auto contract = *md::parse_osi(std::string(root) + "260922C05000000");
      contract.expiry = date;
      analytics::UnderlyingMetrics metrics;
      metrics.symbol = contract.underlying;
      analytics::SliceMetrics slice;
      // As the chain book builds them: only OEX and XEO slices name their root.
      slice.expiry = date;
      slice.expiry_time = contract.expiry_time();
      slice.style = contract.style;
      metrics.slices.push_back(slice);
      StubSource source(metrics);
      const auto summary = get(source, "/api/underlyings/" + metrics.symbol + "/summary");
      const auto& expiry = summary["expiries"][0];
      const auto last_date = contract.settlement == md::Settlement::AM ? md::previous_business_day(date) : date;
      const auto minute = std::string_view(root) == "SPXW" ? 0 : 15;
      const auto last = md::new_york_to_utc(last_date, md::regular_close_hour(last_date), minute);
      EXPECT_EQ(expiry["last_trade"], md::format_timestamp(last));
      EXPECT_EQ(expiry["auto_close"], md::format_timestamp(last - 5 * md::kNanosPerMinute));
      const auto chain = get(source, "/api/underlyings/" + metrics.symbol + "/chain?expiry=" + expiry["id"].get<std::string>());
      EXPECT_EQ(chain["expiry"]["last_trade"], expiry["last_trade"]);
      EXPECT_EQ(chain["expiry"]["auto_close"], expiry["auto_close"]);
    }
  }
}

TEST(Api, ChainReturnsBothSidesOfEveryStrike) {
  StubSource source;
  const json chain = get(source, "/api/underlyings/SPX/chain?expiry=2026-10-22PM");
  ASSERT_EQ(chain["strikes"].size(), 41u);
  const json& atm = chain["strikes"][20];
  EXPECT_DOUBLE_EQ(atm["strike"].get<double>(), 5000.0);
  EXPECT_TRUE(atm["call"]["iv"].is_number());
  EXPECT_TRUE(atm["put"]["delta"].is_number());
  EXPECT_TRUE(atm["call"]["vendor_iv"].is_null());  // the synthetic feed sends none

  const json narrow = get(source, "/api/underlyings/SPX/chain?expiry=2026-10-22PM&window=0.02");
  EXPECT_EQ(narrow["strikes"].size(), 9u);  // 4900..5100
}

TEST(Api, ExposureModesAndAllMetricsHaveAlignedTotalsAndLevels) {
  StubSource source;
  const auto original = get(source, "/api/underlyings/SPX/exposure?window=0");
  const auto named = get(source, "/api/underlyings/SPX/exposure?window=0&convention=long_calls_short_puts");
  const auto deprecated = get(source, "/api/underlyings/SPX/exposure?window=0&convention=open_interest");
  EXPECT_EQ(original, named);
  EXPECT_EQ(original, deprecated);
  EXPECT_EQ(original["convention"], "long_calls_short_puts");
  EXPECT_EQ(original["slice"], "all");
  for (const auto name : analytics::kExposureNames) {
    const auto total = std::string("total_") + name;
    EXPECT_EQ(original[total].size(), original["strikes"].size());
    EXPECT_EQ(original["expiries"][0][name], original[total]);
    EXPECT_TRUE(original["exposure"][name].is_number());
    EXPECT_TRUE(original["exposure"]["levels"][name].contains("flip"));
    EXPECT_TRUE(original["exposure"]["levels"][name].contains("positive_wall"));
    EXPECT_TRUE(original["exposure"]["levels"][name].contains("negative_wall"));
  }
  const auto short_all = get(source, "/api/underlyings/SPX/exposure?convention=short_all");
  EXPECT_LT(short_all["exposure"]["gex"].get<double>(), 0);
  EXPECT_TRUE(short_all["exposure"]["gamma_flip"].is_null());
  const auto flow = get(source, "/api/underlyings/SPX/exposure?convention=customer_flow");
  EXPECT_EQ(flow["exposure"]["available"], false);
  EXPECT_TRUE(flow["exposure"]["unavailable_reason"].is_string());
  for (const auto name : analytics::kExposureNames) {
    EXPECT_TRUE(flow["exposure"][name].is_null());
    EXPECT_TRUE(flow["expiries"][0][name][0].is_null());
    EXPECT_TRUE(flow[std::string("total_") + name][0].is_null());
  }
  // The base publication remains untouched by request-specific calculations.
  EXPECT_EQ(original, get(source, "/api/underlyings/SPX/exposure?window=0"));
  for (const auto query : {"convention=bad", "convention=", "slice=bad", "slice="})
    EXPECT_TRUE(get(source, std::string("/api/underlyings/SPX/exposure?") + query, 400).contains("error"));
}

TEST(Api, ExposureSlicePrecedesDisplayLimitsAndSummaryIgnoresWindow) {
  test::SyntheticChain chain;
  auto m = analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of);
  // A priced fixture with three expiry buckets; first is same-day at market time.
  auto later = m.slices[0];
  m.slices[0].expiry = md::new_york_time(m.as_of).date;
  m.slices.push_back(later);
  later.expiry.day += 1;
  m.slices.push_back(later);
  m = analytics::exposure_view(std::move(m));
  StubSource source(m);
  const auto ex = get(source, "/api/underlyings/SPX/exposure?slice=ex_0dte&expiries=1&window=0.001");
  ASSERT_EQ(ex["expiries"].size(), 1u);
  EXPECT_EQ(ex["expiries"][0]["expiry"], "2026-10-22");
  const auto full = get(source, "/api/underlyings/SPX/exposure?slice=ex_0dte&expiries=8&window=0");
  EXPECT_EQ(ex["exposure"], full["exposure"]);
  const auto today = get(source, "/api/underlyings/SPX/exposure?slice=0dte");
  ASSERT_EQ(today["expiries"].size(), 1u);
  EXPECT_EQ(today["expiries"][0]["expiry"], "2026-09-22");
  EXPECT_EQ(today["as_of"], md::format_timestamp(chain.as_of));
  const auto all = get(source, "/api/underlyings/SPX/exposure");
  for (const auto name : analytics::kExposureNames) {
    const double total = all["exposure"][name];
    EXPECT_NEAR(total, today["exposure"][name].get<double>() + full["exposure"][name].get<double>(),
                std::max(1.0, std::abs(total) * 1e-5));
  }
}

TEST(Api, ExposureMatrixIsAlignedByStrike) {
  StubSource source;
  const json exposure = get(source, "/api/underlyings/SPX/exposure?window=0.05");
  const auto strikes = exposure["strikes"].get<std::vector<double>>();
  ASSERT_EQ(exposure["expiries"].size(), 1u);
  EXPECT_EQ(exposure["expiries"][0]["gex"].size(), strikes.size());
  EXPECT_EQ(exposure["total_gex"].size(), strikes.size());
}

TEST(Api, SurfaceHasLogMoneynessPoints) {
  StubSource source;
  const json surface = get(source, "/api/underlyings/SPX/surface");
  const json& points = surface["expiries"][0]["points"];
  ASSERT_FALSE(points.empty());
  EXPECT_TRUE(points[0]["k"].is_number());
}

TEST(Api, SurfaceAddsSabrOnlyWhenRequested) {
  StubSource source;
  const json plain = get(source, "/api/underlyings/SPX/surface");
  EXPECT_FALSE(plain.contains("sabr_beta"));
  EXPECT_FALSE(plain["expiries"][0].contains("sabr"));
  EXPECT_FALSE(plain["expiries"][0]["points"][0].contains("sabr_iv"));
  for (const auto* beta : {"1", "0.5", "fit"}) {
    const json surface = get(source, std::string("/api/underlyings/SPX/surface?sabr_beta=") + beta);
    const json& expiry = surface["expiries"][0];
    ASSERT_EQ(expiry["sabr_status"], "ok") << expiry["sabr_reason"];
    const json& fit = expiry["sabr"];
    EXPECT_GT(fit["alpha"].get<double>(), 0);
    EXPECT_EQ(fit["beta_calibrated"], std::string_view(beta) == "fit");
    if (std::string_view(beta) != "fit") { EXPECT_DOUBLE_EQ(fit["beta"].get<double>(), std::stod(beta)); }
    EXPECT_LT(fit["rmse_vol_points"].get<double>(), 1);
    EXPECT_TRUE(fit["butterfly_ok"].is_boolean());
    EXPECT_TRUE(expiry["points"][0]["sabr_iv"].is_number());
    EXPECT_EQ(surface["sabr_beta"], std::string_view(beta) == "fit" ? json("fit") : json(std::stod(beta)));
    EXPECT_TRUE(surface["sabr_calendar_violations"].is_array());
    // The SVI and SSVI fields are unchanged by the overlay.
    EXPECT_EQ(surface["expiries"][0]["svi"], plain["expiries"][0]["svi"]);
    EXPECT_EQ(surface["ssvi"], plain["ssvi"]);
  }
  // Betas lie on a 0.1 grid, which bounds the overlays cached per snapshot.
  EXPECT_EQ(get(source, "/api/underlyings/SPX/surface?sabr_beta=0.50")["sabr_beta"], 0.5);
  for (const auto* bad : {"1.5", "-0.1", "nan", "yes", "", "0.25", "0.55", "0.123"})
    EXPECT_TRUE(get(source, std::string("/api/underlyings/SPX/surface?sabr_beta=") + bad, 400).contains("error")) << bad;
  get(source, "/api/underlyings/SPX/surface?sabr_beta=1&expiries=61", 400);
  get(source, "/api/underlyings/SPX/surface?expiries=61", 200);
  test::capture_contract("analytics", "GET", "/api/underlyings/SPX/surface?sabr_beta=0.5",
                         server::handle_api({"GET", "/api/underlyings/SPX/surface?sabr_beta=0.5"}, source));
}

/// Three SVI-shaped expiries, enough for a Heston fit.
analytics::UnderlyingMetrics heston_metrics() {
  analytics::UnderlyingMetrics m;
  m.symbol = "SPX"; m.spot = 5000; m.version = 1;
  m.as_of = md::new_york_to_utc({2026, 9, 23}, 16, 0);
  for (int days : {14, 45, 120}) {
    analytics::SliceMetrics slice;
    slice.expiry = md::date_from_days(md::days_since_epoch({2026, 9, 23}) + days);
    slice.expiry_time = md::new_york_to_utc(slice.expiry, 16, 0);
    slice.years = days / 365.0;
    slice.forward.forward = 5000; slice.forward.discount = 1; slice.forward.ok = true;
    const analytics::SviParameters p{.015 * slice.years, .1 * slice.years, -.55, .025, .15};
    for (int j = 0; j <= 30; ++j) {
      const double k = -.3 * std::sqrt(slice.years / .25) + .45 * std::sqrt(slice.years / .25) * j / 30;
      analytics::StrikeMetrics row;
      row.strike = 5000 * std::exp(k);
      row.iv = analytics::svi_iv(p, k, slice.years);
      auto& side = k >= 0 ? row.call : row.put;
      side.bid = 1; side.ask = 1.1; side.mid = 1.05;
      side.bid_iv = row.iv - .002; side.ask_iv = row.iv + .002;
      slice.strikes.push_back(row);
    }
    m.slices.push_back(slice);
  }
  return m;
}

TEST(Api, HestonIsAResearchFitOverTheLeadingExpiries) {
  StubSource source(heston_metrics());
  const json heston = get(source, "/api/underlyings/SPX/heston");
  ASSERT_EQ(heston["status"], "ok") << heston["reason"];
  for (const auto* key : {"v0", "kappa", "theta", "xi", "rho"}) EXPECT_GT(std::abs(heston["parameters"][key].get<double>()), 0) << key;
  EXPECT_TRUE(heston["feller"].is_boolean());
  EXPECT_LT(heston["rmse_vol_points"].get<double>(), 2);
  EXPECT_NE(heston["model"].get<std::string>().find("nothing in OpenPort's analytics"), std::string::npos);
  ASSERT_EQ(heston["expiries"].size(), 3U);
  for (const auto& expiry : heston["expiries"]) {
    EXPECT_GT(expiry["points"].get<int>(), 5);
    EXPECT_LE(expiry["points"].get<int>(), 25);
    EXPECT_TRUE(expiry["rmse_vol_points"].is_number());
    EXPECT_TRUE(expiry["svi_rmse_vol_points"].is_number());
    EXPECT_TRUE(expiry["ssvi_rmse_vol_points"].is_number());
    EXPECT_TRUE(expiry["reason"].is_null());
  }
  // Cached per snapshot and expiry count.
  EXPECT_EQ(get(source, "/api/underlyings/SPX/heston"), heston);
  const json one = get(source, "/api/underlyings/SPX/heston?expiries=1");
  EXPECT_EQ(one["status"], "too_few_points");
  EXPECT_TRUE(one["parameters"].is_null());
  EXPECT_TRUE(one["feller"].is_null());
  EXPECT_TRUE(one["rmse_vol_points"].is_null());
  EXPECT_EQ(one["expiries"].size(), 1U);
  get(source, "/api/underlyings/SPX/heston?expiries=0", 400);
  test::capture_contract("analytics", "GET", "/api/underlyings/SPX/heston",
                         server::handle_api({"GET", "/api/underlyings/SPX/heston"}, source));
}

TEST(Api, SlowFitsRunOnTheFitWorkerOnePerSnapshot) {
  StubSource source(heston_metrics());
  StubSource chain;
  const auto caller = std::this_thread::get_id();
  // A SABR overlay is deferred the same way, to the process's one fit worker, which runs
  // its jobs in order. Its completion holds that worker until released, so the Heston
  // fit queued behind it is still pending when the second Heston read arrives.
  std::promise<void> release;
  std::promise<std::thread::id> sabr_thread;
  std::string sabr_body;
  server::handle_api_async({"GET", "/api/underlyings/SPX/surface?sabr_beta=0.7"}, chain,
                           [&, held = release.get_future().share()](server::ApiResponse r) {
    sabr_body = r.body;
    sabr_thread.set_value(std::this_thread::get_id());
    if (std::this_thread::get_id() != caller) held.wait();
  });
  using Answer = std::pair<server::ApiResponse, std::thread::id>;
  std::promise<Answer> first, second;
  server::handle_api_async({"GET", "/api/underlyings/SPX/heston"}, source, [&](server::ApiResponse response) {
    first.set_value({std::move(response), std::this_thread::get_id()});
  });
  server::handle_api_async({"GET", "/api/underlyings/SPX/heston"}, source, [&](server::ApiResponse response) {
    second.set_value({std::move(response), std::this_thread::get_id()});
  });
  release.set_value();
  auto [response, thread] = first.get_future().get();
  const auto [busy, busy_thread] = second.get_future().get();
  // One fit per snapshot: the second read was refused while the first was queued.
  EXPECT_EQ(busy_thread, caller) << "a busy read completes on the calling thread";
  EXPECT_EQ(busy.status, 503);
  EXPECT_EQ(busy.retry_after, 2);
  EXPECT_EQ(json::parse(busy.body)["error"]["code"], "FIT_BUSY");
  EXPECT_NE(thread, caller);
  ASSERT_EQ(response.status, 200);
  EXPECT_EQ(json::parse(response.body)["status"], "ok");
  // Cached now: answered at once, on this thread, identically to the sync route.
  std::optional<server::ApiResponse> cached;
  server::handle_api_async({"GET", "/api/underlyings/SPX/heston"}, source,
                           [&](server::ApiResponse r) { cached = std::move(r); });
  ASSERT_TRUE(cached);
  EXPECT_EQ(cached->body, response.body);
  EXPECT_EQ(server::handle_api({"GET", "/api/underlyings/SPX/heston"}, source).body, response.body);

  EXPECT_NE(sabr_thread.get_future().get(), caller);
  EXPECT_EQ(json::parse(sabr_body)["sabr_beta"], 0.7);
  // The plain surface is not deferred.
  bool plain_now = false;
  server::handle_api_async({"GET", "/api/underlyings/SPX/surface"}, chain, [&](server::ApiResponse) { plain_now = true; });
  EXPECT_TRUE(plain_now);
}

TEST(Api, ErrorsAreJson) {
  StubSource source;
  EXPECT_TRUE(get(source, "/api/underlyings/QQQ/summary", 404).contains("error"));
  // An underlying the server does not carry, in any spelling, is not one to wait for.
  for (const auto* missing : {"/api/underlyings/QQQ/chain", "/api/underlyings/spx/summary", "/api/underlyings/ZZZ"}) {
    const auto response = server::handle_api({"GET", missing}, source);
    EXPECT_EQ(response.status, 404) << missing;
    EXPECT_EQ(response.retry_after, 0) << missing;
    EXPECT_EQ(json::parse(response.body)["error"]["code"], "UNKNOWN_UNDERLYING") << missing;
  }
  EXPECT_TRUE(get(source, "/api/underlyings/SPX/chain?expiry=2030-01-01PM", 404).contains("error"));
  EXPECT_TRUE(get(source, "/api/nope", 404).contains("error"));
  const auto post = server::handle_api({"POST", "/api/status"}, source);
  EXPECT_EQ(post.status, 405);
  EXPECT_EQ(post.allow, "GET, HEAD");
  // A write route read with GET is 405 with its own methods, not an unknown endpoint.
  const auto kill = server::handle_api({"GET", "/api/risk/kill"}, source);
  EXPECT_EQ(kill.status, 405);
  EXPECT_EQ(kill.allow, "POST");
  EXPECT_EQ(server::allowed_methods("/api/orders/12"), "GET, HEAD, PUT, DELETE");
  EXPECT_EQ(server::allowed_methods("/api/orders/what-if"), "POST");
  EXPECT_EQ(server::allowed_methods("/api/replay/orders/12/preview"), "POST");
  EXPECT_EQ(server::allowed_methods("/api/playbooks/staged/abc/send"), "POST");
  EXPECT_EQ(server::allowed_methods("/api/playbooks/staged/mode"), "PUT");
  EXPECT_EQ(server::allowed_methods("/api/orders/"), "");
  EXPECT_EQ(server::allowed_methods("/api/nope"), "");
}

// A route may echo a query value in its JSON answer; a value that is not UTF-8 is the
// request's fault, a 400, not a 500 when the answer is printed.
TEST(Api, QueryValuesThatAreNotUtf8AreMalformed) {
  StubSource source;
  EXPECT_EQ(get(source, "/api/underlyings/SPX/chain?expiry=%ff", 400)["error"]["code"], "INVALID_REQUEST");
  EXPECT_EQ(get(source, "/api/underlyings/SPX/chain?expiry=%c3%a9", 404)["error"]["message"], "no expiry \xc3\xa9");
}

// Every market view refuses a key it does not take, as probability, flow and the
// scanner already did, instead of answering its default view without a signal.
TEST(Api, MarketViewsRefuseQueryParametersTheyDoNotTake) {
  StubSource source;
  for (const auto* target : {"/api/status?x=1", "/api/underlyings/SPX?bogus=1", "/api/underlyings/SPX/summary?window=0.1",
                             "/api/underlyings/SPX/chain?windw=0.01", "/api/underlyings/SPX/chain?expirys=3",
                             "/api/underlyings/SPX/exposure?covention=short_all", "/api/underlyings/SPX/surface?expiry=x",
                             "/api/underlyings/SPX/heston?window=0.1", "/api/underlyings/SPX/volatility?acount=main",
                             "/api/underlyings/SPX/candles?intervl=1m"}) {
    EXPECT_EQ(get(source, target, 400)["error"]["code"], "INVALID_REQUEST") << target;
  }
  EXPECT_EQ(get(source, "/api/underlyings/SPX/chain?windw=0.01", 400)["error"]["message"], "unknown query parameter windw");
  // The documented keys still work.
  for (const auto* target : {"/api/status", "/api/underlyings/SPX/chain?expiry=2026-10-22PM&window=0.02",
                             "/api/underlyings/SPX/exposure?expiries=2&window=0.05&convention=short_all&slice=all",
                             "/api/underlyings/SPX/surface?expiries=2&window=0.1", "/api/underlyings/SPX/candles?interval=1m&limit=5"}) {
    EXPECT_FALSE(get(source, target).contains("error")) << target;
  }
}

TEST(Api, RejectsMalformedAndOutOfRangeNumbers) {
  StubSource source;
  for (const std::string value : {"", "0", "501", "-1", "1.5", "1e2", "nan", "inf",
                                  "999999999999999999999999", "8junk", " 8"}) {
    EXPECT_TRUE(
        get(source, "/api/underlyings/SPX/exposure?expiries=" + value, 400).contains("error"));
  }
  for (const std::string value :
       {"", "-0.1", "1.01", "nan", "inf", "1e999", "0.1junk", " 0.1", "0.1 ", "0x1p-4", "0x0", ".",
        "+", "1e", "1e+", "1e-", "1e-999", "1e-310"}) {
    EXPECT_TRUE(get(source, "/api/underlyings/SPX/chain?window=" + value, 400).contains("error"));
  }
  for (const auto value : {"0", "-0", "+.5", ".5", "1.", "1e-2", "+1.0E-2", "0e-999"})
    EXPECT_FALSE(
        get(source, std::string("/api/underlyings/SPX/chain?window=") + value).contains("error"));
  EXPECT_FALSE(get(source, "/api/underlyings/SPX/surface?expiries=500&window=1").contains("error"));
  EXPECT_FALSE(get(source, "/api/underlyings/SPX/exposure?expiries=1&window=0").contains("error"));
  EXPECT_TRUE(get(source, "/api/underlyings/SPX/chain?window=2&window=0.5", 400).contains("error"));
  EXPECT_TRUE(get(source, "/api/underlyings/SPX/chain?window=1e-999", 400).contains("error"));
}

TEST(Api, TickMessageCarriesVersions) {
  StubSource source;
  const json tick = json::parse(server::tick_message(source));
  EXPECT_EQ(tick["type"], "tick");
  EXPECT_EQ(tick["underlyings"][0]["symbol"], "SPX");
  EXPECT_TRUE(tick["underlyings"][0]["version"].is_number());
}

TEST(Api, OexAndXeoHaveDistinctPmExpiryIds) {
  analytics::ChainBook book;
  book.apply(md::ContractDefinition{0, *md::parse_osi("OEX261016C03000000")});
  book.apply(md::ContractDefinition{1, *md::parse_osi("XEO261016C03000000")});
  book.apply(md::UnderlyingQuote{"OEX", 1, 0, 0, 3000});
  const auto as_of = md::new_york_to_utc({2026, 9, 22}, 12, 0);
  StubSource source(analytics::analyze(book.underlyings().at("OEX"), book, as_of));
  const auto summary = get(source, "/api/underlyings/OEX/summary");
  ASSERT_EQ(summary["expiries"].size(), 2u);
  std::set<std::string> ids;
  for (const auto& expiry : summary["expiries"]) ids.insert(expiry["id"].get<std::string>());
  EXPECT_EQ(ids, (std::set<std::string>{"2026-10-16PM-OEX", "2026-10-16PM-XEO"}));
  for (const auto& id : ids)
    EXPECT_EQ(get(source, "/api/underlyings/OEX/chain?expiry=" + id)["expiry"]["id"], id);
}

TEST(WebServer, ServesTheApiAndTheAppShellOverHttp) {
  // A fresh private directory: a fixed name would be shared with any other run of this test.
  const test::RecordingFile site;
  const auto& root = site.directory;
  std::filesystem::create_directories(root / "assets");
  std::ofstream(root / "index.html") << "<!doctype html><title>OpenPort</title>";
  std::ofstream(root / "assets" / "app-1234.js") << "console.log('hi')";

  StubSource source;
  server::WebServer web("127.0.0.1", 0, root, [&source](const server::ApiRequest& r) {
    return server::handle_api(r, source);
  });
  web.start(1);
  const std::string base = "http://127.0.0.1:" + std::to_string(web.port());

  net::HttpClient http;
  const auto status = http.get(base + "/api/status");
  EXPECT_EQ(status.status, 200);
  EXPECT_EQ(json::parse(status.body)["provider"]["name"], "cboe");

  const auto shell = http.get(base + "/");
  EXPECT_EQ(shell.status, 200);
  EXPECT_NE(shell.body.find("OpenPort"), std::string::npos);

  const auto route = http.get(base + "/chain/SPX");  // client-side route -> app shell
  EXPECT_EQ(route.status, 200);
  EXPECT_NE(route.body.find("OpenPort"), std::string::npos);

  EXPECT_EQ(http.get(base + "/assets/app-1234.js").status, 200);
  EXPECT_EQ(http.get(base + "/assets/missing.js").status, 404);
  EXPECT_EQ(http.get(base + "/../etc/passwd").status, 400);

  web.stop();
}

TEST(Api, PublishesMarketAndAnalyticsProvenance) {
  StubSource source;
  auto status = get(source, "/api/status");
  auto tick = json::parse(server::tick_message(source));
  for (auto* j : {&status, &tick}) {
    const auto& session = (*j)["underlyings"][0]["session"];
    ASSERT_TRUE(session.is_object());
    EXPECT_TRUE(session["open"].is_boolean());
    EXPECT_TRUE(session["note"].is_string());
    EXPECT_TRUE(session["name"] == "regular" || session["name"] == "curb" ||
                session["name"] == "global" || session["name"] == "closed");
    EXPECT_EQ(session["open"], session["name"] != "closed");
    ASSERT_TRUE((*j)["market"].is_object());
    EXPECT_TRUE((*j)["market"]["open"].is_boolean());
    EXPECT_TRUE((*j)["market"]["note"].is_string());
    EXPECT_TRUE((*j)["market"].contains("next_open"));
  }
  for (const auto view : {"summary", "chain", "exposure", "surface"}) {
    auto j = get(source, std::string("/api/underlyings/SPX/") + view);
    EXPECT_EQ(j["spot_source"], "quote");
  }
  auto summary = get(source, "/api/underlyings/SPX/summary");
  EXPECT_EQ(summary["american_approximation"], false);
  const json coverage{{"options", 82}, {"quoted", 82}, {"priced", 82}, {"open_interest", 82}, {"volume", 0}};
  EXPECT_EQ(summary["coverage"], coverage);
  EXPECT_EQ(summary["expiries"][0]["coverage"], coverage);
  EXPECT_EQ(summary["expiries"][0]["style"], "european");
  EXPECT_EQ(summary["exposure"]["oi_coverage"], 1.0);
}

TEST(Api, MissingQuotesAndOiAreNullWhileReceivedZerosStayZero) {
  analytics::ChainBook book;
  const auto as_of = md::new_york_to_utc({2026, 9, 22}, 12, 0);
  book.apply(md::UnderlyingQuote{"SPY", as_of, 100, 100, 100});
  book.apply(md::ContractDefinition{0, *md::parse_osi("SPY261022C00100000")});
  book.apply(md::ContractDefinition{1, *md::parse_osi("SPY261022P00100000")});
  book.apply(md::ContractDefinition{2, *md::parse_osi("SPY1261022C00100000")});
  book.apply(md::OptionQuote{1, as_of, 0, 2, 0, 1});
  book.apply(md::OpenInterest{1, as_of, 0});
  StubSource source(analytics::analyze(book.underlyings().at("SPY"), book, as_of));
  auto chain = get(source, "/api/underlyings/SPY/chain");
  auto& row = chain["strikes"][0];
  for (const auto key : {"bid", "ask", "mid", "oi"}) EXPECT_TRUE(row["call"][key].is_null());
  EXPECT_EQ(row["put"]["bid"], 0);
  EXPECT_EQ(row["put"]["ask"], 2);
  EXPECT_EQ(row["put"]["mid"], 1);
  EXPECT_EQ(row["put"]["oi"], 0);
  EXPECT_EQ(chain["expiry"]["style"], "american");
  EXPECT_EQ(chain["expiry"]["coverage"]["options"], 2);
  EXPECT_EQ(chain["expiry"]["coverage"]["quoted"], 1);
  EXPECT_EQ(chain["expiry"]["coverage"]["open_interest"], 1);
}

TEST(Api, AmericanApproximationAndPartialExposureCoverageAreExplicit) {
  test::SyntheticChain original;
  analytics::ChainBook book;
  for (md::InstrumentId id = 0; id < 82; ++id) {
    const auto* s = original.book.option(id);
    auto c = s->contract;
    c.underlying = "SPY";
    c.root = "SPY";
    c.style = pricing::ExerciseStyle::American;
    book.apply(md::ContractDefinition{id, c});
    book.apply(md::OptionQuote{id, original.as_of, s->bid, s->ask, 1, 1});
    if (id < 41) book.apply(md::OpenInterest{id, original.as_of, 0});
  }
  analytics::AnalyticsOptions options;
  options.deamericanize = false;
  StubSource source(
      analytics::analyze(book.underlyings().at("SPY"), book, original.as_of, options));
  auto summary = get(source, "/api/underlyings/SPY/summary");
  EXPECT_EQ(summary["spot_source"], "parity");
  EXPECT_EQ(summary["american_approximation"], true);
  EXPECT_EQ(summary["coverage"],
            (json{{"options", 82}, {"quoted", 82}, {"priced", 82}, {"open_interest", 41}, {"volume", 0}}));
  EXPECT_EQ(summary["expiries"][0]["style"], "american");
  EXPECT_EQ(summary["exposure"]["oi_coverage"], .5);
  auto exposure = get(source, "/api/underlyings/SPY/exposure?window=0.001");
  EXPECT_EQ(exposure["exposure"]["oi_coverage"], .5);
  auto chain = get(source, "/api/underlyings/SPY/chain");
  EXPECT_EQ(chain["expiry"]["coverage"], summary["coverage"]);
  EXPECT_EQ(chain["expiry"]["style"], "american");
  EXPECT_EQ(chain["strikes"][0]["call"]["oi"], 0);
  EXPECT_TRUE(chain["strikes"][40]["call"]["oi"].is_null());
}

TEST(Api, UnanchoredUnquotedChainStillReportsMissingDataAndCoverage) {
  analytics::ChainBook book;
  book.apply(md::ContractDefinition{0, *md::parse_osi("SPY261022C00100000")});
  const auto as_of = md::new_york_to_utc({2026, 9, 22}, 12, 0);
  StubSource source(analytics::analyze(book.underlyings().at("SPY"), book, as_of));
  auto summary = get(source, "/api/underlyings/SPY/summary");
  EXPECT_TRUE(summary["spot"].is_null());
  EXPECT_TRUE(summary["spot_source"].is_null());
  EXPECT_EQ(summary["american_approximation"], false);
  EXPECT_EQ(summary["coverage"],
            (json{{"options", 1}, {"quoted", 0}, {"priced", 0}, {"open_interest", 0}, {"volume", 0}}));
  EXPECT_TRUE(summary["exposure"]["oi_coverage"].is_null());
  for (const auto view : {"chain", "exposure", "surface"}) {
    auto j = get(source, std::string("/api/underlyings/SPY/") + view);
    EXPECT_TRUE(j["spot_source"].is_null());
    EXPECT_TRUE(j["spot"].is_null());
  }
}

TEST(Api, RateSourcesAndDeamericanisationAreIncludedInBothExpiryViews) {
  for (bool curve : {false, true}) {
    analytics::ChainBook book;
    md::InstrumentId id = 0;
    const auto as_of = md::new_york_to_utc({2026, 9, 22}, 16, 0);
    test::add_american_expiry(book, as_of, {2027, 9, 22}, id, 100, 80, 2.5, 17, 101);
    analytics::AnalyticsOptions options;
    if (curve)
      options.discount_curve =
          analytics::DiscountCurve::from_points("SPX", {{.25, .045}, {1, .045}});
    StubSource source(analytics::analyze(book.underlyings().at("SPY"), book, as_of, options));
    const auto summary = get(source, "/api/underlyings/SPY/summary");
    const auto chain = get(source, "/api/underlyings/SPY/chain");
    EXPECT_EQ(summary["american_approximation"], false);
    bool positive_eep = false;
    for (const auto& row : chain["strikes"]) {
      for (const auto side : {"call", "put"}) {
        const auto& quote = row[side];
        EXPECT_TRUE(quote["eep"].is_number());
        positive_eep = positive_eep || quote["eep"].get<double>() > .01;
        const double strike = row["strike"].get<double>();
        const auto& pair = book.underlyings().at("SPY").expiries.begin()->second.strikes.at(strike);
        const auto* raw = book.option(std::string_view(side) == "call" ? pair.call : pair.put);
        EXPECT_NEAR(quote["bid"].get<double>(), raw->bid, .000051);
        EXPECT_NEAR(quote["ask"].get<double>(), raw->ask, .000051);
        EXPECT_NEAR(quote["mid"].get<double>(), raw->mid(), .000051);
      }
    }
    EXPECT_TRUE(positive_eep);
    for (const auto& expiry : {summary["expiries"][0], chain["expiry"]}) {
      EXPECT_EQ(expiry["rate_source"], curve ? "curve" : "assumed");
      EXPECT_EQ(expiry["rate_curve_symbol"], curve ? json("SPX") : json(nullptr));
      EXPECT_EQ(expiry["rate_fitted"], false);
      EXPECT_TRUE(expiry["rate_stderr"].is_null());
      EXPECT_EQ(expiry["deamericanized"], true);
      EXPECT_EQ(expiry["eep_model"], "leisen_reimer");
    }
  }
  StubSource european;
  EXPECT_TRUE(get(european, "/api/underlyings/SPX/chain")["strikes"][0]["call"]["eep"].is_null());
  const auto expiry = get(european, "/api/underlyings/SPX/chain")["expiry"];
  EXPECT_EQ(expiry["rate_source"], "parity");
  EXPECT_EQ(expiry["rate_fitted"], true);
  ASSERT_TRUE(expiry["rate_stderr"].is_number());
  EXPECT_GE(expiry["rate_stderr"].get<double>(), 0);
  EXPECT_EQ(expiry["deamericanized"], false);
  EXPECT_TRUE(expiry["eep_model"].is_null());
  EXPECT_TRUE(expiry["rate_curve_symbol"].is_null());
}

}  // namespace

namespace {
class VolatilitySource final : public server::MetricsSource {
 public:
  std::shared_ptr<const analytics::UnderlyingMetrics> snapshot;
  mutable server::CandleStore store;
  mutable std::atomic<int> event_reads{0};
  std::vector<trading::PlanEvent> calendar;
  std::shared_ptr<const server::TradingView> plan;
  using server::MetricsSource::trading_view;
  std::shared_ptr<const server::TradingView> trading_view(std::string_view account) const override {
    return account == "practice" ? plan : nullptr;
  }
  std::vector<trading::PlanEvent> event_calendar() const override { return calendar; }
  std::vector<std::string> symbols() const override { return {"SPX"}; }
  std::shared_ptr<const analytics::UnderlyingMetrics> metrics(const std::string& symbol) const override {
    return symbol == "SPX" ? snapshot : nullptr;
  }
  server::EngineStatus status() const override { return {}; }
  const server::CandleStore* candles() const override { return &store; }
  std::vector<analytics::EventLabel> events() const override {
    ++event_reads;
    return {{{2026, 9, 23}, "Supplied label"}};
  }
};

TEST(Api, VolatilityShapeUsesNullsForMissingMetricsAndExplicitReasons) {
  analytics::UnderlyingMetrics metrics;
  metrics.symbol = "SPX";
  metrics.as_of = md::new_york_to_utc({2026, 9, 22}, 15, 0);
  VolatilitySource source;
  source.snapshot = std::make_shared<const analytics::UnderlyingMetrics>(metrics);
  const auto body = get(source, "/api/underlyings/SPX/volatility");
  for (const auto* key : {"mfiv", "atm", "skew", "term", "realized", "vrp", "implied_moves", "sources"})
    EXPECT_TRUE(body.contains(key)) << key;
  EXPECT_EQ(body["as_of"], md::format_timestamp(metrics.as_of));
  EXPECT_TRUE(body["spot"].is_null()); EXPECT_TRUE(body["forward"].is_null());
  EXPECT_EQ(body["units"], "vol_points");
  ASSERT_EQ(body["mfiv"]["constant"].size(), 5u);
  EXPECT_EQ(body["mfiv"]["constant"][1]["days"], 30);
  EXPECT_TRUE(body["mfiv"]["constant"][1]["vol"].is_null());
  EXPECT_TRUE(body["mfiv"]["constant"][1]["near"].is_null());
  EXPECT_EQ(body["mfiv"]["constant"][1]["reason"], "target_not_bracketed");
  EXPECT_TRUE(body["skew"]["delta25"]["rr"].is_null());
  EXPECT_TRUE(body["realized"]["daily_as_of"].is_null());
  EXPECT_EQ(body["realized"]["windows"].size(), 6u);
  EXPECT_TRUE(body["realized"]["windows"][0]["close_to_close"]["vol"].is_null());
  EXPECT_EQ(body["realized"]["windows"][0]["close_to_close"]["reason"], "insufficient_history");
  EXPECT_TRUE(body["vrp"]["spread"].is_null());
  EXPECT_TRUE(body["vrp"]["ratio"].is_null());
  EXPECT_EQ(body["implied_moves"]["sessions"][1]["label"], "Supplied label");
  EXPECT_TRUE(body["implied_moves"]["sessions"][0]["points"].is_null());
  EXPECT_EQ(body, get(source, "/api/underlyings/SPX/volatility"));
  EXPECT_EQ(source.event_reads, 1);
  get(source, "/api/underlyings/QQQ/volatility", 404);
}

TEST(Api, VolatilityUsesSnapshotCacheAndRetainsCloseOnlyHistory) {
  test::SyntheticChain chain;
  auto metrics = analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of);
  VolatilitySource source;
  source.snapshot = std::make_shared<const analytics::UnderlyingMetrics>(metrics);
  auto day = md::days_since_epoch({2026, 8, 1});
  std::vector<md::Bar> bars;
  for (int i = 0; i < 30; ++day) {
    const auto date = md::date_from_days(day);
    const auto time = md::new_york_to_utc(date, 9, 30);
    if (!md::market_session(time).open) continue;
    const double close = 100 + (i % 4);
    bars.push_back({time, 0, 104, 99, close});
    ++i;
  }
  source.store.merge_days("SPX", bars);
  const auto body = get(source, "/api/underlyings/SPX/volatility");
  EXPECT_EQ(body["mfiv"]["expiries"].size(), 1u);
  EXPECT_TRUE(body["mfiv"]["expiries"][0]["vol"].is_number());
  EXPECT_EQ(body["skew"]["delta_convention"], analytics::kDeltaConvention);
  const auto& rv = body["realized"]["windows"][2];
  EXPECT_TRUE(rv["close_to_close"]["vol"].is_number());
  EXPECT_EQ(rv["parkinson"]["vol"], rv["close_to_close"]["vol"]);
  EXPECT_EQ(rv["parkinson"]["fallback"], true);
  EXPECT_TRUE(source.store.bars("SPX", server::BarInterval::Day, 100).empty());
  EXPECT_EQ(body, get(source, "/api/underlyings/SPX/volatility"));
  // A different snapshot owner, even with the same symbol/version, cannot reuse it.
  metrics.slices.clear();
  source.snapshot = std::make_shared<const analytics::UnderlyingMetrics>(metrics);
  EXPECT_TRUE(get(source, "/api/underlyings/SPX/volatility")["mfiv"]["expiries"].empty());
}
TEST(Api, EventVolatilityReadsCurrentAccountCalendarsAndDeduplicatesImports) {
  test::SyntheticChain chain;
  VolatilitySource source;
  source.snapshot = std::make_shared<const analytics::UnderlyingMetrics>(analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of));
  source.calendar = {{"earnings", "2026-09-25", "SPX", "after_close", "Earnings"},
      {"earnings", "2026-09-25", "OTHER", "before_open", "Wrong underlying"}};
  auto plan = std::make_shared<server::TradingView>();
  plan->config.rules.events = source.calendar;
  plan->config.rules.events.push_back({"earnings", "2026-09-29", "SPX", "before_open", "Plan only"});
  source.plan = plan;
  auto body = get(source, "/api/underlyings/SPX/volatility?account=practice");
  test::capture_contract("analytics", "GET", "/api/underlyings/SPX/volatility?account=practice",
      server::handle_api({"GET", "/api/underlyings/SPX/volatility?account=practice"}, source));
  ASSERT_EQ(body["event_volatility"].size(), 3u);
  EXPECT_EQ(body["event_volatility"][1]["label"], "Earnings · AMC");
  EXPECT_EQ(body["event_volatility"][1]["session"], "2026-09-28");
  EXPECT_TRUE(body["event_volatility"][1]["time"].is_null());
  EXPECT_EQ(body["event_volatility"][1]["reason"], "event_not_bracketed");
  EXPECT_EQ(get(source, "/api/underlyings/SPX/volatility")["event_volatility"].size(), 2u);
  source.plan = std::make_shared<const server::TradingView>();
  EXPECT_EQ(get(source, "/api/underlyings/SPX/volatility?account=practice")["event_volatility"].size(), 2u);
  EXPECT_EQ(source.event_reads, 1);
}
TEST(Api, EventVolatilityKeepsOneEventPerDateAndSessionAcrossSources) {
  test::SyntheticChain chain;
  VolatilitySource source;
  source.snapshot = std::make_shared<const analytics::UnderlyingMetrics>(analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of));
  source.calendar = {{"earnings", "2026-09-25", "SPX", "after_close", "Earnings"}};
  auto plan = std::make_shared<server::TradingView>();
  plan->config.rules.events = {{"earnings", "2026-09-25", "SPX", "after_close", "Q3 results"},
      {"earnings", "2026-09-25", "SPX", "after_close", "Earnings"}};
  source.plan = plan;
  const auto events = get(source, "/api/underlyings/SPX/volatility?account=practice")["event_volatility"];
  std::vector<std::string> labels;
  for (const auto& e : events) if (e["session"] == "2026-09-28") labels.push_back(e["label"]);
  ASSERT_EQ(labels.size(), 1u);
  EXPECT_EQ(labels[0], "Earnings; Q3 results · AMC");
}
}  // namespace

namespace {
TEST(Api, ConcurrentVolatilityRequestsShareOneColdComputationAndSurfaceFits) {
  test::SyntheticChain chain;
  VolatilitySource source;
  source.snapshot = std::make_shared<const analytics::UnderlyingMetrics>(
      analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of));
  const auto surface = get(source, "/api/underlyings/SPX/surface");
  std::vector<std::future<server::ApiResponse>> requests;
  for (int i = 0; i < 4; ++i) requests.push_back(std::async(std::launch::async, [&] {
    return server::handle_api({"GET", "/api/underlyings/SPX/volatility"}, source);
  }));
  std::string first;
  for (auto& request : requests) {
    const auto result = request.get();
    EXPECT_EQ(result.status, 200);
    if (first.empty()) first = result.body;
    EXPECT_EQ(result.body, first);
  }
  EXPECT_EQ(source.event_reads, 1);
  EXPECT_EQ(surface, get(source, "/api/underlyings/SPX/surface"));
}

TEST(Api, ChainVolumeDistinguishesUnknownZeroAndReportedContracts) {
  test::SyntheticChain chain;
  chain.book.apply(md::OptionVolume{0, chain.as_of, 123});
  chain.book.apply(md::OptionVolume{1, chain.as_of, 0});
  StubSource source(analytics::analyze(chain.book.underlyings().at("SPX"), chain.book, chain.as_of));
  const auto body = get(source, "/api/underlyings/SPX/chain?expiry=2026-10-22PM");
  EXPECT_EQ(body["strikes"][0]["call"]["volume"], 123);
  EXPECT_EQ(body["strikes"][0]["put"]["volume"], 0);
  EXPECT_TRUE(body["strikes"][1]["call"]["volume"].is_null());
  EXPECT_EQ(body["expiry"]["coverage"]["volume"], 2);
  EXPECT_EQ(get(source, "/api/underlyings/SPX/summary")["coverage"]["volume"], 2);
}

}  // namespace

namespace {
TEST(Api, ContractFixture) {
  const StubSource source;
  for (const auto* path : {"/api/status", "/api/underlyings/SPX", "/api/underlyings/SPX/summary", "/api/underlyings/SPX/chain",
      "/api/underlyings/SPX/exposure", "/api/underlyings/SPX/exposure?convention=short_all&slice=ex_0dte",
      "/api/underlyings/SPX/exposure?convention=customer_flow", "/api/underlyings/SPX/exposure?slice=0dte",
      "/api/underlyings/SPX/surface", "/api/underlyings/SPX/volatility", "/api/underlyings/SPX/candles",
      "/api/underlyings/SPX/series", "/api/underlyings/SPX/surface-history", "/api/volatility/scanner"}) {
    const auto response = server::handle_api({"GET", path}, source);
    EXPECT_EQ(response.status, 200) << response.body;
    test::capture_contract("analytics", "GET", path, response);
  }
  test::capture_contract("analytics", "GET", "/api/underlyings/UNKNOWN/summary",
                         server::handle_api({"GET", "/api/underlyings/UNKNOWN/summary"}, source));
}
}  // namespace
