#pragma once

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <set>
#include <nlohmann/json.hpp>
#include "margin_detail.hpp"
#include "openport/trading/history.hpp"
#include "openport/trading/session.hpp"

namespace nlohmann {
template <class T> struct adl_serializer<std::optional<T>> {
  static void to_json(json& j, const std::optional<T>& value) { if (value) j = *value; else j = nullptr; }
  static void from_json(const json& j, std::optional<T>& value) {
    if (j.is_null()) value.reset(); else value = j.get<T>();
  }
};
}  // namespace nlohmann
namespace openport::md {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Date, year, month, day)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ScheduledDay, date, name, closed, close_hour, overnight_until)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(OptionContract, root, underlying, expiry, strike, type, style, settlement, multiplier, standard)
}  // namespace openport::md
namespace openport::trading {
using Json = nlohmann::json;
inline void to_json(Json& j, Money m) { j = m.micros(); }
inline void from_json(const Json& j, Money& m) { m = Money::from_micros(j.get<std::int64_t>()); }
inline void to_json(Json& j, Reason r) { j = to_string(r); }
inline void from_json(const Json& j, Reason& r) {
  const auto text = j.get<std::string>();
  for (int i = 0; i <= static_cast<int>(kLastReason); ++i) {
    const auto candidate = static_cast<Reason>(i);
    if (to_string(candidate) == text) { r = candidate; return; }
  }
  throw TradingError(Reason::JOURNAL_CORRUPT, "Unknown recorded reason code");
}
/// Schema 1 records predate account rules. Their original keys stay required;
/// only keys introduced by schema 2 fall back to defaults.
template <class T> void added_field(const Json& j, const char* key, T& value) {
  if (const auto it = j.find(key); it != j.end()) it->get_to(value);
}
inline void to_json(Json& j, const RuleEvidence& e) {
  if (!e.contract.empty()) {
    j = Json{{"contract", e.contract}, {"contracts", e.contracts}, {"volume", e.volume}, {"percent", e.percent}};
  } else {
    j = Json{{"underlying", e.underlying}, {"order_dollar_delta", e.order_dollar_delta},
             {"held_dollar_delta", e.held_dollar_delta}, {"other_account", e.other_account}};
  }
}
inline void from_json(const Json& j, RuleEvidence& e) {
  added_field(j, "underlying", e.underlying); added_field(j, "order_dollar_delta", e.order_dollar_delta);
  added_field(j, "held_dollar_delta", e.held_dollar_delta); added_field(j, "other_account", e.other_account);
  added_field(j, "contract", e.contract); added_field(j, "contracts", e.contracts);
  added_field(j, "volume", e.volume); added_field(j, "percent", e.percent);
}
inline void to_json(Json& j, const Decision& d) {
  j = Json{{"code", d.code}, {"message", d.message}, {"actual", d.actual}, {"limit", d.limit}, {"scope", d.scope}};
  if (d.evidence) j["evidence"] = *d.evidence;
}
inline void from_json(const Json& j, Decision& d) {
  j.at("code").get_to(d.code); j.at("message").get_to(d.message);
  j.at("actual").get_to(d.actual); j.at("limit").get_to(d.limit); j.at("scope").get_to(d.scope);
  added_field(j, "evidence", d.evidence);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Trail, unit, value)
inline void to_json(Json& j, const Trigger& t) {
  j = Json{{"source", t.source}, {"direction", t.direction}, {"level", t.level}};
  // Only conditional triggers record their terms; every other trigger keeps its bytes.
  if (!t.symbol.empty()) j["symbol"] = t.symbol;
  if (!t.study.empty()) j["study"] = t.study;
  if (t.source == TriggerSource::Time) j["minute"] = t.minute;
  if (t.reference != TriggerReference::BidAsk) j["reference"] = t.reference;
  if (t.trail) j["trail"] = *t.trail;
}
inline void from_json(const Json& j, Trigger& t) {
  j.at("source").get_to(t.source); j.at("direction").get_to(t.direction); j.at("level").get_to(t.level);
  added_field(j, "symbol", t.symbol); added_field(j, "study", t.study); added_field(j, "minute", t.minute);
  added_field(j, "reference", t.reference); added_field(j, "trail", t.trail);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ExitSpec, trigger, limit_price)
inline void to_json(Json& j, AlertScope scope) {
  constexpr const char* names[] = {"contract", "spread", "underlying", "account"};
  j = names[static_cast<int>(scope)];
}
inline void from_json(const Json& j, AlertScope& scope) {
  const auto name = j.get<std::string>();
  constexpr const char* names[] = {"contract", "spread", "underlying", "account"};
  for (int i = 0; i < 4; ++i) if (name == names[i]) { scope = static_cast<AlertScope>(i); return; }
  throw TradingError(Reason::JOURNAL_CORRUPT, "Unknown recorded alert scope");
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Bracket, stop_loss, take_profit)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Leg, symbol, side, ratio)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(CounterExposure, account, underlying, dollar_delta)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(OpeningRuleInputs, counter_positions, volumes)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AlertCondition, scope, metric, symbol, legs, direction, level)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AlertSpec, label, condition, repeat)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Alert, id, spec, created, actor, armed, fired, fired_at, value)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Walk, step, seconds, limit)
inline void to_json(Json& j, const OrderRequest& r) {
  j = Json{{"client_order_id", r.client_order_id}, {"symbol", r.symbol}, {"side", r.side}, {"type", r.type}, {"tif", r.tif},
           {"quantity", r.quantity}, {"limit_price", r.limit_price}, {"trigger", r.trigger}, {"bracket", r.bracket},
           {"legs", r.legs}, {"tags", r.tags}, {"note", r.note}, {"exits_only", r.exits_only}};
  // Only an order naming a trade records it, so every other order keeps its bytes.
  if (!r.group.empty()) j["group"] = r.group;
  if (r.good_till) j["good_till"] = *r.good_till;
  if (r.walk) j["walk"] = *r.walk;
  // Chains came later: written only when used, so other requests keep their bytes.
  if (!r.then.empty()) j["then"] = r.then;
  if (!r.oco.empty()) j["oco"] = r.oco;
}
inline void from_json(const Json& j, OrderRequest& r) {
  j.at("client_order_id").get_to(r.client_order_id); j.at("symbol").get_to(r.symbol); j.at("side").get_to(r.side);
  j.at("type").get_to(r.type); j.at("tif").get_to(r.tif); j.at("quantity").get_to(r.quantity);
  j.at("limit_price").get_to(r.limit_price);
  added_field(j, "trigger", r.trigger); added_field(j, "bracket", r.bracket); added_field(j, "legs", r.legs);
  added_field(j, "tags", r.tags); added_field(j, "note", r.note); added_field(j, "exits_only", r.exits_only);
  added_field(j, "group", r.group);
  added_field(j, "good_till", r.good_till);
  added_field(j, "walk", r.walk);
  added_field(j, "then", r.then); added_field(j, "oco", r.oco);
}
inline void to_json(Json& j, const OrderChangeRecord& c) {
  j = Json{{"time", c.time}, {"actor", c.actor}, {"previous_quantity", c.previous_quantity}};
  if (c.quantity) j["quantity"] = *c.quantity;
  if (c.limit_price) j["limit_price"] = *c.limit_price;
  if (c.trigger_level) j["trigger_level"] = *c.trigger_level;
  if (c.previous_limit_price) j["previous_limit_price"] = *c.previous_limit_price;
  if (c.previous_trigger_level) j["previous_trigger_level"] = *c.previous_trigger_level;
  if (!c.decision.ok()) j["decision"] = c.decision;
  if (c.time_in_force) j["time_in_force"] = *c.time_in_force;
  if (c.previous_time_in_force) j["previous_time_in_force"] = *c.previous_time_in_force;
  if (c.walk) {
    j["walk"] = *c.walk;
    j["previous_walk"] = c.previous_walk;
  }
}
inline void from_json(const Json& j, OrderChangeRecord& c) {
  j.at("time").get_to(c.time); j.at("actor").get_to(c.actor); j.at("previous_quantity").get_to(c.previous_quantity);
  added_field(j, "quantity", c.quantity); added_field(j, "limit_price", c.limit_price);
  added_field(j, "trigger_level", c.trigger_level); added_field(j, "previous_limit_price", c.previous_limit_price);
  added_field(j, "previous_trigger_level", c.previous_trigger_level); added_field(j, "decision", c.decision);
  added_field(j, "time_in_force", c.time_in_force); added_field(j, "previous_time_in_force", c.previous_time_in_force);
  if (j.contains("walk")) c.walk.emplace(j.at("walk").get<std::optional<Walk>>());
  added_field(j, "previous_walk", c.previous_walk);
}
inline void to_json(Json& j, const QueueSpot& q) {
  j = Json{{"price", q.price}, {"ahead", q.ahead}, {"earned", q.earned}, {"displayed", q.displayed},
           {"observation", q.observation}, {"joined", q.joined}, {"updated", q.updated}, {"source", q.source}};
  if (q.volume) j["volume"] = *q.volume;
}
inline void from_json(const Json& j, QueueSpot& q) {
  j.at("price").get_to(q.price); j.at("ahead").get_to(q.ahead); j.at("earned").get_to(q.earned);
  j.at("displayed").get_to(q.displayed); j.at("observation").get_to(q.observation);
  j.at("joined").get_to(q.joined); j.at("updated").get_to(q.updated); j.at("source").get_to(q.source);
  added_field(j, "volume", q.volume);
}
inline void to_json(Json& j, const Order& o) {
  j = Json{{"id", o.id}, {"request", o.request}, {"status", o.status}, {"filled_quantity", o.filled_quantity},
           {"filled_notional", o.filled_notional}, {"accepted_at", o.accepted_at}, {"day_end", o.day_end},
           {"reason", o.reason}, {"system", o.system}, {"role", o.role}, {"parent", o.parent}, {"oco", o.oco},
           {"stop_loss", o.stop_loss}, {"take_profit", o.take_profit}, {"triggered_at", o.triggered_at}, {"actor", o.actor}};
  // Only a changed order records its submitted terms; every other order keeps its bytes.
  if (o.submitted) j["submitted"] = *o.submitted;
  // Likewise an order's end and its changes, once it has them.
  if (o.ended_at != 0) j["ended_at"] = o.ended_at;
  if (!o.changes.empty()) j["changes"] = o.changes;
  if (o.changes_dropped != 0) j["changes_dropped"] = o.changes_dropped;
  if (o.reduce_only) j["reduce_only"] = true;
  if (o.limit_ticks) j["limit_ticks"] = *o.limit_ticks;
  if (o.walked_at != 0) j["walked_at"] = o.walked_at;
  if (o.opening_counted) j["opening_counted"] = true;
  // And a chained order's links.
  if (o.chained != 0) j["chained"] = o.chained;
  if (o.chained_from != 0) j["chained_from"] = o.chained_from;
  // The optional fill models' state, only while they use it.
  if (o.queue) j["queue"] = *o.queue;
  if (o.rejoined_at != 0) j["rejoined_at"] = o.rejoined_at;
  if (o.stress_ticks != 0) j["stress_ticks"] = o.stress_ticks;
}
inline void from_json(const Json& j, Order& o) {
  j.at("id").get_to(o.id); j.at("request").get_to(o.request); j.at("status").get_to(o.status);
  j.at("filled_quantity").get_to(o.filled_quantity); j.at("filled_notional").get_to(o.filled_notional);
  j.at("accepted_at").get_to(o.accepted_at); j.at("day_end").get_to(o.day_end); j.at("reason").get_to(o.reason);
  added_field(j, "system", o.system); added_field(j, "role", o.role); added_field(j, "parent", o.parent);
  added_field(j, "oco", o.oco); added_field(j, "stop_loss", o.stop_loss); added_field(j, "take_profit", o.take_profit);
  added_field(j, "triggered_at", o.triggered_at); added_field(j, "actor", o.actor);
  added_field(j, "submitted", o.submitted); added_field(j, "reduce_only", o.reduce_only);
  added_field(j, "ended_at", o.ended_at); added_field(j, "changes", o.changes);
  added_field(j, "changes_dropped", o.changes_dropped);
  added_field(j, "limit_ticks", o.limit_ticks);
  added_field(j, "walked_at", o.walked_at);
  added_field(j, "opening_counted", o.opening_counted);
  added_field(j, "chained", o.chained); added_field(j, "chained_from", o.chained_from);
  added_field(j, "queue", o.queue); added_field(j, "rejoined_at", o.rejoined_at);
  added_field(j, "stress_ticks", o.stress_ticks);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FillContext, spot, spot_source, iv, delta, years, equity, floor_room, buying_power)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Excursion, pnl, time, spot)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(TrailingReview, peak, triggered)
inline void to_json(Json& j, const TradeReview& r) {
  j = Json{{"worst", r.worst}, {"best", r.best}, {"planned_risk", r.planned_risk}, {"finished", r.finished}};
  if (r.since) j["since"] = *r.since;
  if (r.trailing) j["trailing"] = *r.trailing;
}
inline void from_json(const Json& j, TradeReview& r) {
  j.at("worst").get_to(r.worst); j.at("best").get_to(r.best); j.at("planned_risk").get_to(r.planned_risk);
  j.at("finished").get_to(r.finished); added_field(j, "since", r.since); added_field(j, "trailing", r.trailing);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(DayNote, plan, review, time)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FillQuote, bid, ask, bid_size, ask_size, left, quoted)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FillFees, commission, clearing, regulatory, index)
inline void to_json(Json& j, const Fill& f) {
  j = Json{{"id", f.id}, {"order_id", f.order_id}, {"symbol", f.symbol}, {"side", f.side}, {"quantity", f.quantity},
           {"price", f.price}, {"fee", f.fee}, {"observation", f.observation}, {"quote_time", f.quote_time},
           {"time", f.time}, {"context", f.context}, {"actor", f.actor}};
  if (f.quote) j["quote"] = *f.quote;
  if (f.fees) j["fees"] = *f.fees;
  // Only a fill a named feed priced records it; every other fill keeps its bytes.
  if (!f.feed.empty()) j["feed"] = f.feed;
  if (f.stress_ticks != 0) j["stress_ticks"] = f.stress_ticks;
  if (f.queued) j["queued"] = true;
}
inline void from_json(const Json& j, Fill& f) {
  j.at("id").get_to(f.id); j.at("order_id").get_to(f.order_id); j.at("symbol").get_to(f.symbol);
  j.at("side").get_to(f.side); j.at("quantity").get_to(f.quantity); j.at("price").get_to(f.price);
  j.at("fee").get_to(f.fee); j.at("observation").get_to(f.observation);
  j.at("quote_time").get_to(f.quote_time); j.at("time").get_to(f.time);
  added_field(j, "context", f.context); added_field(j, "actor", f.actor); added_field(j, "quote", f.quote);
  added_field(j, "fees", f.fees); added_field(j, "feed", f.feed);
  added_field(j, "stress_ticks", f.stress_ticks); added_field(j, "queued", f.queued);
}
inline void to_json(Json& j, const QuoteObservation& q) {
  j = Json{{"symbol", q.symbol}, {"observation", q.observation}, {"time", q.time}, {"bid", q.bid}, {"ask", q.ask},
           {"bid_size", q.bid_size}, {"ask_size", q.ask_size}};
  // Only a quote first given before its time records that; others keep their bytes.
  if (q.quoted != 0) j["quoted"] = q.quoted;
  if (!q.feed.empty()) j["feed"] = q.feed;
  if (q.modelled) j["modelled"] = true;
}
inline void from_json(const Json& j, QuoteObservation& q) {
  j.at("symbol").get_to(q.symbol); j.at("observation").get_to(q.observation); j.at("time").get_to(q.time);
  j.at("bid").get_to(q.bid); j.at("ask").get_to(q.ask); j.at("bid_size").get_to(q.bid_size);
  j.at("ask_size").get_to(q.ask_size); added_field(j, "quoted", q.quoted); added_field(j, "feed", q.feed);
  added_field(j, "modelled", q.modelled);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_ONLY_SERIALIZE(Valuation, symbol, time, delta, gamma, vega, theta, spot, forward, discount, years, smile_iv, valid, spot_source)
inline void from_json(const Json& j, Valuation& v) {
  j.at("symbol").get_to(v.symbol); j.at("time").get_to(v.time); j.at("delta").get_to(v.delta);
  j.at("gamma").get_to(v.gamma); j.at("vega").get_to(v.vega); j.at("theta").get_to(v.theta);
  j.at("spot").get_to(v.spot); j.at("forward").get_to(v.forward); j.at("discount").get_to(v.discount);
  j.at("years").get_to(v.years); j.at("smile_iv").get_to(v.smile_iv); j.at("valid").get_to(v.valid);
  added_field(j, "spot_source", v.spot_source);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Exposure, dollar_delta, dollar_gamma_1pct, vega, theta)
inline void to_json(Json& j, const ExposureLimits& e) {
  j = Json{{"dollar_delta", e.dollar_delta}, {"vega", e.vega}};
  if (e.dollar_gamma_1pct) j["dollar_gamma_1pct"] = *e.dollar_gamma_1pct;
  if (e.theta) j["theta"] = *e.theta;
  if (e.worst_grid_loss) j["worst_grid_loss"] = *e.worst_grid_loss;
  if (e.short_vega) j["short_vega"] = *e.short_vega;
}
inline void from_json(const Json& j, ExposureLimits& e) {
  j.at("dollar_delta").get_to(e.dollar_delta); j.at("vega").get_to(e.vega);
  added_field(j, "dollar_gamma_1pct", e.dollar_gamma_1pct); added_field(j, "theta", e.theta);
  added_field(j, "worst_grid_loss", e.worst_grid_loss); added_field(j, "short_vega", e.short_vega);
}
inline void to_json(Json& j, const Limits& l) {
  j = Json{{"max_order_contracts", l.max_order_contracts}, {"price_band_absolute", l.price_band_absolute}, {"price_band_relative", l.price_band_relative}, {"aggregate", l.aggregate}, {"per_underlying", l.per_underlying}, {"underlying_overrides", l.underlying_overrides}, {"max_daily_loss", l.max_daily_loss}, {"max_quote_age", l.max_quote_age}, {"max_valuation_age", l.max_valuation_age}};
  if (!l.tag_overrides.empty()) j["tag_overrides"] = l.tag_overrides;
  if (!l.playbook_overrides.empty()) j["playbook_overrides"] = l.playbook_overrides;
}
inline void from_json(const Json& j, Limits& l) {
  j.at("max_order_contracts").get_to(l.max_order_contracts);
  j.at("price_band_absolute").get_to(l.price_band_absolute);
  j.at("price_band_relative").get_to(l.price_band_relative);
  j.at("aggregate").get_to(l.aggregate);
  j.at("per_underlying").get_to(l.per_underlying);
  j.at("underlying_overrides").get_to(l.underlying_overrides);
  j.at("max_daily_loss").get_to(l.max_daily_loss);
  j.at("max_quote_age").get_to(l.max_quote_age);
  j.at("max_valuation_age").get_to(l.max_valuation_age);
  added_field(j, "tag_overrides", l.tag_overrides); added_field(j, "playbook_overrides", l.playbook_overrides);
}
inline void to_json(Json& j, const Guardrails& g) {
  j = Json{{"soft_floor", g.soft_floor}, {"soft_floor_percent", g.soft_floor_percent}, {"max_opening_trades", g.max_opening_trades},
           {"cooldown_loss", g.cooldown_loss}, {"cooldown_minutes", g.cooldown_minutes}, {"profit_lock", g.profit_lock}};
  // The discipline guardrails appear only when set, so other settings keep their bytes.
  if (g.loss_streak != 0) j["loss_streak"] = g.loss_streak;
  if (g.size_creep_percent != 0) j["size_creep_percent"] = g.size_creep_percent;
  if (g.size_creep_window != 0) j["size_creep_window"] = g.size_creep_window;
  if (g.size_creep_block) j["size_creep_block"] = true;
}
inline void from_json(const Json& j, Guardrails& g) {
  j.at("soft_floor").get_to(g.soft_floor); j.at("soft_floor_percent").get_to(g.soft_floor_percent);
  j.at("max_opening_trades").get_to(g.max_opening_trades); j.at("cooldown_loss").get_to(g.cooldown_loss);
  j.at("cooldown_minutes").get_to(g.cooldown_minutes); j.at("profit_lock").get_to(g.profit_lock);
  for (const auto* key : {"loss_streak", "size_creep_percent", "size_creep_window"})
    if (const auto it = j.find(key); it != j.end() && !it->is_number_integer())
      throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded discipline guardrails must be integers");
  added_field(j, "loss_streak", g.loss_streak); added_field(j, "size_creep_percent", g.size_creep_percent);
  added_field(j, "size_creep_window", g.size_creep_window); added_field(j, "size_creep_block", g.size_creep_block);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(TiltFlag, time, code, message)
inline void to_json(Json& j, const GuardrailState& g) {
  j = Json{{"opening_trades", g.opening_trades}, {"cooldown_until", g.cooldown_until},
           {"latched", g.latched}, {"owns_kill", g.owns_kill}};
  if (g.trade_limit_order != 0) j["trade_limit_order"] = g.trade_limit_order;
  if (g.losing_closes != 0) j["losing_closes"] = g.losing_closes;
  if (!g.opening_sizes.empty()) j["opening_sizes"] = g.opening_sizes;
  if (!g.tilt.empty()) j["tilt"] = g.tilt;
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(KillChange, time, action, reason, previous, actor)
inline void from_json(const Json& j, GuardrailState& g) {
  added_field(j, "opening_trades", g.opening_trades); added_field(j, "cooldown_until", g.cooldown_until);
  added_field(j, "latched", g.latched); added_field(j, "owns_kill", g.owns_kill);
  added_field(j, "trade_limit_order", g.trade_limit_order);
  added_field(j, "losing_closes", g.losing_closes); added_field(j, "opening_sizes", g.opening_sizes);
  added_field(j, "tilt", g.tilt);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ScenarioConfig, spot_percent, vol_points, vol_floor)
inline constexpr std::array<const char*, 3> kReviewSteps{"warning", "forfeit", "cap"};
inline constexpr std::array<const char*, 3> kPayoutFloors{"keep", "reset", "starting_balance"};
template <class E, std::size_t N>
void named_to_json(Json& j, E value, const std::array<const char*, N>& names);
template <class E, std::size_t N>
void named_from_json(const Json& j, E& value, const std::array<const char*, N>& names);
inline void to_json(Json& j, ReviewStep v) { named_to_json(j, v, kReviewSteps); }
inline void from_json(const Json& j, ReviewStep& v) { named_from_json(j, v, kReviewSteps); }
inline void to_json(Json& j, PayoutFloor v) { named_to_json(j, v, kPayoutFloors); }
inline void from_json(const Json& j, PayoutFloor& v) { named_from_json(j, v, kPayoutFloors); }
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_ONLY_SERIALIZE(PayoutReview, min_hold_seconds, max_trade_percent, open_loss, ladder, cap)
inline void from_json(const Json& j, PayoutReview& r) {
  for (const auto* key : {"min_hold_seconds", "max_trade_percent"})
    if (!j.at(key).is_number_integer()) throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded payout review limits must be integers");
  j.at("min_hold_seconds").get_to(r.min_hold_seconds); j.at("max_trade_percent").get_to(r.max_trade_percent);
  j.at("open_loss").get_to(r.open_loss); j.at("ladder").get_to(r.ladder); j.at("cap").get_to(r.cap);
}
inline void to_json(Json& j, const PayoutRules& p) {
  j = Json{{"qualifying_profit", p.qualifying_profit}, {"qualifying_days", p.qualifying_days},
           {"withdrawal_percent", p.withdrawal_percent}, {"split_percent", p.split_percent}, {"minimum", p.minimum}, {"caps", p.caps}};
  if (!p.consistency_percents.empty()) j["consistency_percents"] = p.consistency_percents;
  if (p.buffer != Money{}) j["buffer"] = p.buffer;
  if (p.buffer_payouts != 0) j["buffer_payouts"] = p.buffer_payouts;
  if (p.review) j["review"] = *p.review;
  if (p.after_payout != PayoutFloor::Keep) j["after_payout"] = p.after_payout;
  if (p.reset_percent != 100) j["reset_percent"] = p.reset_percent;
}
inline void from_json(const Json& j, PayoutRules& p) {
  j.at("qualifying_profit").get_to(p.qualifying_profit); j.at("qualifying_days").get_to(p.qualifying_days);
  j.at("withdrawal_percent").get_to(p.withdrawal_percent); j.at("split_percent").get_to(p.split_percent);
  j.at("minimum").get_to(p.minimum); j.at("caps").get_to(p.caps);
  if (const auto it = j.find("consistency_percents"); it != j.end()) {
    if (!it->is_array()) throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded payout consistency must be an array");
    for (const auto& percent : *it)
      if (!percent.is_number_integer() || percent < 1 || percent > 100)
        throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded payout consistency must contain integers from 1 to 100");
  }
  added_field(j, "consistency_percents", p.consistency_percents);
  added_field(j, "buffer", p.buffer);
  if (const auto it = j.find("buffer_payouts"); it != j.end() &&
      (!it->is_number_integer() || *it < 0 || *it > 100))
    throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded buffer_payouts must be an integer from 0 to 100");
  added_field(j, "buffer_payouts", p.buffer_payouts);
  added_field(j, "review", p.review); added_field(j, "after_payout", p.after_payout);
  if (const auto it = j.find("reset_percent"); it != j.end() && (!it->is_number_integer() || *it < 1 || *it > 100))
    throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded reset_percent must be an integer from 1 to 100");
  added_field(j, "reset_percent", p.reset_percent);
}
inline void to_json(Json& j, MarginMode mode) { j = mode == MarginMode::Portfolio ? "portfolio" : "strategy"; }
inline void from_json(const Json& j, MarginMode& mode) {
  const auto value = j.get<std::string>();
  if (value != "strategy" && value != "portfolio") throw TradingError(Reason::JOURNAL_CORRUPT, "Unknown recorded margin mode");
  mode = value == "portfolio" ? MarginMode::Portfolio : MarginMode::Strategy;
}
inline void to_json(Json& j, AccountType type) {
  j = type == AccountType::Cash ? "cash" : type == AccountType::Ira ? "ira" : "margin";
}
inline void from_json(const Json& j, AccountType& type) {
  const auto value = j.get<std::string>();
  if (value != "margin" && value != "cash" && value != "ira") throw TradingError(Reason::JOURNAL_CORRUPT, "Unknown recorded account type");
  type = value == "cash" ? AccountType::Cash : value == "ira" ? AccountType::Ira : AccountType::Margin;
}
/// A rule's named choice, recorded as text; an unknown name is a corrupt journal.
template <class E, std::size_t N>
void named_to_json(Json& j, E value, const std::array<const char*, N>& names) {
  j = names.at(static_cast<std::size_t>(value));
}
template <class E, std::size_t N>
void named_from_json(const Json& j, E& value, const std::array<const char*, N>& names) {
  const auto text = j.get<std::string>();
  for (std::size_t i = 0; i < N; ++i)
    if (text == names[i]) { value = static_cast<E>(i); return; }
  throw TradingError(Reason::JOURNAL_CORRUPT, "Unknown recorded rule choice: " + text);
}
inline constexpr std::array<const char*, 2> kProfitBases{"equity", "balance"};
inline constexpr std::array<const char*, 4> kDailyLossBases{"equity", "balance", "higher", "peak"};
inline constexpr std::array<const char*, 2> kBreachActions{"lock", "fail"};
inline constexpr std::array<const char*, 2> kConsistencyBases{"total", "positive_days"};
inline constexpr std::array<const char*, 2> kDrawdownBases{"equity", "balance"};
inline constexpr std::array<const char*, 3> kOpenLossBases{"amount", "day_profit", "drawdown_room"};
inline constexpr std::array<const char*, 3> kOpenLossActions{"flatten", "block_adds", "fail"};
inline void to_json(Json& j, ProfitBasis v) { named_to_json(j, v, kProfitBases); }
inline void from_json(const Json& j, ProfitBasis& v) { named_from_json(j, v, kProfitBases); }
inline void to_json(Json& j, DailyLossBasis v) { named_to_json(j, v, kDailyLossBases); }
inline void from_json(const Json& j, DailyLossBasis& v) { named_from_json(j, v, kDailyLossBases); }
inline void to_json(Json& j, BreachAction v) { named_to_json(j, v, kBreachActions); }
inline void from_json(const Json& j, BreachAction& v) { named_from_json(j, v, kBreachActions); }
inline void to_json(Json& j, ConsistencyBasis v) { named_to_json(j, v, kConsistencyBases); }
inline void from_json(const Json& j, ConsistencyBasis& v) { named_from_json(j, v, kConsistencyBases); }
inline void to_json(Json& j, DrawdownBasis v) { named_to_json(j, v, kDrawdownBases); }
inline void from_json(const Json& j, DrawdownBasis& v) { named_from_json(j, v, kDrawdownBases); }
inline void to_json(Json& j, OpenLossBasis v) { named_to_json(j, v, kOpenLossBases); }
inline void from_json(const Json& j, OpenLossBasis& v) { named_from_json(j, v, kOpenLossBases); }
inline void to_json(Json& j, OpenLossAction v) { named_to_json(j, v, kOpenLossActions); }
inline void from_json(const Json& j, OpenLossAction& v) { named_from_json(j, v, kOpenLossActions); }
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_ONLY_SERIALIZE(OpenLossCap, basis, amount, percent, action)
inline void from_json(const Json& j, OpenLossCap& c) {
  if (!j.at("percent").is_number_integer()) throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded open-loss percent must be an integer");
  j.at("basis").get_to(c.basis); j.at("amount").get_to(c.amount); j.at("percent").get_to(c.percent); j.at("action").get_to(c.action);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_ONLY_SERIALIZE(ScalingStep, profit, contracts)
inline void from_json(const Json& j, ScalingStep& step) {
  j.at("profit").get_to(step.profit);
  const auto& contracts = j.at("contracts");
  if (!contracts.is_number_integer() ||
      (contracts.is_number_unsigned() && contracts.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())))
    throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded scaling contracts must be signed 64-bit integers");
  contracts.get_to(step.contracts);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_ONLY_SERIALIZE(SizeScaling, profit_percent, payouts, days, increase_percent, max_balance)
inline void from_json(const Json& j, SizeScaling& r) {
  for (const auto* key : {"profit_percent", "payouts", "days", "increase_percent"}) {
    const auto& v = j.at(key);
    if (!v.is_number_integer() || (v.is_number_unsigned() && v.get<std::uint64_t>() > INT64_MAX))
      throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded size scaling counts must be signed integers");
  }
  j.at("profit_percent").get_to(r.profit_percent); j.at("payouts").get_to(r.payouts);
  j.at("days").get_to(r.days); j.at("increase_percent").get_to(r.increase_percent);
  j.at("max_balance").get_to(r.max_balance);
}
/// The rules recorded only when they differ from their defaults, with those
/// defaults: a plan without them keeps its journal bytes.
inline void to_json(Json& j, const PlanEvent& e) {
  j = {{"kind", e.kind}, {"time", e.time}};
  if (!e.symbol.empty()) j["symbol"] = e.symbol;
  if (!e.session.empty()) j["session"] = e.session;
  if (!e.label.empty()) j["label"] = e.label;
}
inline void from_json(const Json& j, PlanEvent& e) {
  j.at("kind").get_to(e.kind); j.at("time").get_to(e.time);
  added_field(j, "symbol", e.symbol); added_field(j, "session", e.session); added_field(j, "label", e.label);
}
inline Json optional_rule_defaults() {
  const AccountRules d;
  return Json{{"fill_latency_ms", d.fill_latency_ms}, {"impact_ticks", d.impact_ticks}, {"lock_at_start", d.lock_at_start},
              {"profit_basis", d.profit_basis}, {"daily_loss_limit", d.daily_loss_limit},
              {"daily_loss_basis", d.daily_loss_basis}, {"daily_loss_action", d.daily_loss_action},
              {"min_hold_seconds", d.min_hold_seconds}, {"microscalp_seconds", d.microscalp_seconds},
              {"microscalp_percent", d.microscalp_percent}, {"min_trades", d.min_trades},
              {"trade_consistency_percent", d.trade_consistency_percent}, {"consistency_percent", d.consistency_percent},
              {"consistency_basis", d.consistency_basis},
              {"min_trading_days", d.min_trading_days}, {"min_profitable_days", d.min_profitable_days},
              {"profitable_day_profit", d.profitable_day_profit}, {"day_end_minutes", d.day_end_minutes},
              {"account_type", d.account_type}, {"house_margin_percent", d.house_margin_percent},
              {"pm_vol_shock", d.pm_vol_shock},
              {"max_contracts_held", d.max_contracts_held},
              {"max_volume_percent", d.max_volume_percent}, {"no_hedging", d.no_hedging}, {"no_counter_positions", d.no_counter_positions},
              {"require_stop_loss", d.require_stop_loss}, {"max_trade_risk", d.max_trade_risk},
              {"max_trade_risk_percent", d.max_trade_risk_percent},
              {"time_limit_days", d.time_limit_days}, {"inactivity_days", d.inactivity_days},
              {"underlyings", d.underlyings}, {"trading_start", d.trading_start}, {"trading_end", d.trading_end},
              {"flat_time", d.flat_time}, {"no_overnight", d.no_overnight},
               {"scaling", d.scaling}, {"size_scaling", d.size_scaling},
              {"events", d.events}, {"news_before_minutes", d.news_before_minutes}, {"news_after_minutes", d.news_after_minutes},
              {"news_action", d.news_action}, {"hold_restrictions", d.hold_restrictions}, {"hold_cutoff", d.hold_cutoff},
              {"hold_calendar", d.hold_calendar}, {"drawdown_basis", d.drawdown_basis}, {"open_loss_cap", d.open_loss_cap},
              {"minute_volume_percent", d.minute_volume_percent}, {"best_position_percent", d.best_position_percent}};
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FeeSchedule, open, close, leg_cap, clearing, regulatory, index, exercise)
inline void to_json(Json& j, const AccountRules& r) {
  j = Json{{"plan", r.plan}, {"profit_target", r.profit_target}, {"max_drawdown", r.max_drawdown},
           {"drawdown_mode", r.drawdown_mode}, {"buy_only", r.buy_only}, {"buying_power", r.buying_power},
           {"expiry_cutoff", r.expiry_cutoff}, {"phase", r.phase}, {"lock_balance", r.lock_balance},
           {"payouts", r.payouts}, {"defined_risk", r.defined_risk}, {"slippage_ticks", r.slippage_ticks}, {"margin", r.margin}};
  // Preserve existing journal bytes when the optional models and rules are off.
  const Json all{{"fill_latency_ms", r.fill_latency_ms}, {"impact_ticks", r.impact_ticks}, {"lock_at_start", r.lock_at_start},
                 {"profit_basis", r.profit_basis}, {"daily_loss_limit", r.daily_loss_limit},
                 {"daily_loss_basis", r.daily_loss_basis}, {"daily_loss_action", r.daily_loss_action},
                 {"min_hold_seconds", r.min_hold_seconds}, {"microscalp_seconds", r.microscalp_seconds},
                 {"microscalp_percent", r.microscalp_percent}, {"min_trades", r.min_trades},
                 {"trade_consistency_percent", r.trade_consistency_percent}, {"consistency_percent", r.consistency_percent},
                 {"consistency_basis", r.consistency_basis},
                 {"min_trading_days", r.min_trading_days}, {"min_profitable_days", r.min_profitable_days},
                 {"profitable_day_profit", r.profitable_day_profit}, {"day_end_minutes", r.day_end_minutes},
                 {"account_type", r.account_type}, {"house_margin_percent", r.house_margin_percent},
                 {"pm_vol_shock", r.pm_vol_shock},
                 {"max_contracts_held", r.max_contracts_held},
                 {"max_volume_percent", r.max_volume_percent}, {"no_hedging", r.no_hedging}, {"no_counter_positions", r.no_counter_positions},
                 {"require_stop_loss", r.require_stop_loss}, {"max_trade_risk", r.max_trade_risk},
                 {"max_trade_risk_percent", r.max_trade_risk_percent},
                 {"time_limit_days", r.time_limit_days}, {"inactivity_days", r.inactivity_days},
                 {"underlyings", r.underlyings}, {"trading_start", r.trading_start}, {"trading_end", r.trading_end},
              {"flat_time", r.flat_time}, {"no_overnight", r.no_overnight},
                  {"scaling", r.scaling}, {"size_scaling", r.size_scaling},
              {"events", r.events}, {"news_before_minutes", r.news_before_minutes}, {"news_after_minutes", r.news_after_minutes},
              {"news_action", r.news_action}, {"hold_restrictions", r.hold_restrictions}, {"hold_cutoff", r.hold_cutoff},
              {"hold_calendar", r.hold_calendar}, {"drawdown_basis", r.drawdown_basis}, {"open_loss_cap", r.open_loss_cap},
              {"minute_volume_percent", r.minute_volume_percent}, {"best_position_percent", r.best_position_percent}};
  static const auto defaults = optional_rule_defaults();
  for (auto it = all.begin(); it != all.end(); ++it)
    if (it.value() != defaults.at(it.key())) j[it.key()] = it.value();
  if (r.evaluation_fee != Money{}) j["evaluation_fee"] = r.evaluation_fee;
  if (r.reset_fee != Money{}) j["reset_fee"] = r.reset_fee;
  if (r.activation_fee != Money{}) j["activation_fee"] = r.activation_fee;
  if (r.max_resets != 0) j["max_resets"] = r.max_resets;
  if (r.fees) j["fees"] = *r.fees;
  if (r.inside_fill_percent != 0) j["inside_fill_percent"] = r.inside_fill_percent;
  if (r.cash_credit_rate_bps != 0) j["cash_credit_rate_bps"] = r.cash_credit_rate_bps;
  if (r.margin_debit_rate_bps != 0) j["margin_debit_rate_bps"] = r.margin_debit_rate_bps;
  if (r.stock_borrow_rate_bps != 0) j["stock_borrow_rate_bps"] = r.stock_borrow_rate_bps;
  if (r.pin_risk) j["pin_risk"] = true;
  if (r.pin_risk_seed != 0) j["pin_risk_seed"] = r.pin_risk_seed;
  if (r.queue_fills) j["queue_fills"] = true;
  if (r.queue_seed != 0) j["queue_seed"] = r.queue_seed;
  if (r.stop_stress_ticks != 0) j["stop_stress_ticks"] = r.stop_stress_ticks;
  if (r.stop_stress_percent != AccountRules{}.stop_stress_percent) j["stop_stress_percent"] = r.stop_stress_percent;
}
inline void from_json(const Json& j, AccountRules& r) {
  added_field(j, "stock_borrow_rate_bps", r.stock_borrow_rate_bps);
  added_field(j, "margin_debit_rate_bps", r.margin_debit_rate_bps);
  added_field(j, "cash_credit_rate_bps", r.cash_credit_rate_bps);
  added_field(j, "pin_risk", r.pin_risk); added_field(j, "pin_risk_seed", r.pin_risk_seed);
  if (const auto it = j.find("queue_fills"); it != j.end() && !it->is_boolean())
    throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded queue_fills must be a boolean");
  for (const auto* key : {"queue_seed", "stop_stress_ticks", "stop_stress_percent"})
    if (const auto it = j.find(key); it != j.end() && !it->is_number_integer())
      throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded fill settings must be integers");
  added_field(j, "queue_fills", r.queue_fills); added_field(j, "queue_seed", r.queue_seed);
  added_field(j, "stop_stress_ticks", r.stop_stress_ticks); added_field(j, "stop_stress_percent", r.stop_stress_percent);
  j.at("plan").get_to(r.plan); j.at("profit_target").get_to(r.profit_target); j.at("max_drawdown").get_to(r.max_drawdown);
  j.at("drawdown_mode").get_to(r.drawdown_mode); j.at("buy_only").get_to(r.buy_only); j.at("buying_power").get_to(r.buying_power);
  j.at("expiry_cutoff").get_to(r.expiry_cutoff);
  added_field(j, "phase", r.phase); added_field(j, "lock_balance", r.lock_balance); added_field(j, "payouts", r.payouts);
  added_field(j, "defined_risk", r.defined_risk);
  if (const auto it = j.find("slippage_ticks"); it != j.end() && !it->is_number_integer())
    throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded slippage must be an integer");
  added_field(j, "slippage_ticks", r.slippage_ticks); added_field(j, "margin", r.margin);
  for (const auto* key : {"fill_latency_ms", "impact_ticks", "inside_fill_percent"})
    if (const auto it = j.find(key); it != j.end() && !it->is_number_integer())
      throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded fill settings must be integers");
  r.fill_latency_ms = j.value("fill_latency_ms", std::int64_t{0});
  r.impact_ticks = j.value("impact_ticks", std::int64_t{0});
  added_field(j, "inside_fill_percent", r.inside_fill_percent);
  for (const auto* key : {"min_hold_seconds", "microscalp_seconds", "microscalp_percent", "min_trades", "trade_consistency_percent", "consistency_percent", "min_trading_days", "min_profitable_days", "day_end_minutes",
                          "house_margin_percent", "pm_vol_shock", "max_volume_percent", "max_contracts_held", "max_trade_risk_percent",
                          "time_limit_days", "inactivity_days", "max_resets", "minute_volume_percent", "best_position_percent"})
    if (const auto it = j.find(key); it != j.end() && !it->is_number_integer())
      throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded rule counts must be integers");
  added_field(j, "lock_at_start", r.lock_at_start); added_field(j, "profit_basis", r.profit_basis);
  added_field(j, "daily_loss_limit", r.daily_loss_limit); added_field(j, "daily_loss_basis", r.daily_loss_basis);
  added_field(j, "daily_loss_action", r.daily_loss_action);
  added_field(j, "min_hold_seconds", r.min_hold_seconds);
  added_field(j, "microscalp_seconds", r.microscalp_seconds); added_field(j, "microscalp_percent", r.microscalp_percent);
  added_field(j, "min_trades", r.min_trades);
  added_field(j, "trade_consistency_percent", r.trade_consistency_percent);
  added_field(j, "consistency_percent", r.consistency_percent); added_field(j, "consistency_basis", r.consistency_basis);
  added_field(j, "min_trading_days", r.min_trading_days); added_field(j, "min_profitable_days", r.min_profitable_days);
  added_field(j, "profitable_day_profit", r.profitable_day_profit); added_field(j, "day_end_minutes", r.day_end_minutes);
  added_field(j, "evaluation_fee", r.evaluation_fee); added_field(j, "reset_fee", r.reset_fee);
  added_field(j, "activation_fee", r.activation_fee); added_field(j, "max_resets", r.max_resets);
  added_field(j, "fees", r.fees);
  added_field(j, "account_type", r.account_type); added_field(j, "house_margin_percent", r.house_margin_percent);
  added_field(j, "pm_vol_shock", r.pm_vol_shock);
  added_field(j, "max_contracts_held", r.max_contracts_held);
  added_field(j, "max_volume_percent", r.max_volume_percent);
  added_field(j, "no_hedging", r.no_hedging); added_field(j, "no_counter_positions", r.no_counter_positions);
  added_field(j, "require_stop_loss", r.require_stop_loss); added_field(j, "max_trade_risk", r.max_trade_risk);
  added_field(j, "max_trade_risk_percent", r.max_trade_risk_percent);
  added_field(j, "time_limit_days", r.time_limit_days); added_field(j, "inactivity_days", r.inactivity_days);
  added_field(j, "underlyings", r.underlyings);
  for (const auto* key : {"trading_start", "trading_end", "flat_time"})
    if (const auto it = j.find(key); it != j.end() && !it->is_null() && !it->is_number_integer())
      throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded trading hours must be integer minutes");
  added_field(j, "trading_start", r.trading_start); added_field(j, "trading_end", r.trading_end);
  added_field(j, "flat_time", r.flat_time);
  if (j.contains("no_overnight") && !j.at("no_overnight").is_boolean())
    throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded no_overnight must be a boolean");
  added_field(j, "no_overnight", r.no_overnight);
  added_field(j, "scaling", r.scaling);
  added_field(j, "size_scaling", r.size_scaling);
  for (const auto* key : {"news_before_minutes", "news_after_minutes", "hold_cutoff"})
    if (j.contains(key) && !j.at(key).is_number_integer())
      throw TradingError(Reason::JOURNAL_CORRUPT, "Recorded event rule minutes must be integers");
  added_field(j, "events", r.events); added_field(j, "news_before_minutes", r.news_before_minutes);
  added_field(j, "news_after_minutes", r.news_after_minutes); added_field(j, "news_action", r.news_action);
  added_field(j, "hold_restrictions", r.hold_restrictions); added_field(j, "hold_cutoff", r.hold_cutoff);
  added_field(j, "hold_calendar", r.hold_calendar);
  added_field(j, "drawdown_basis", r.drawdown_basis); added_field(j, "open_loss_cap", r.open_loss_cap);
  added_field(j, "minute_volume_percent", r.minute_volume_percent); added_field(j, "best_position_percent", r.best_position_percent);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_ONLY_SERIALIZE(SessionConfig, initial_cash, fee_per_contract, limits, scenarios, rules, guardrails)
inline void from_json(const Json& j, SessionConfig& c) {
  j.at("initial_cash").get_to(c.initial_cash); j.at("fee_per_contract").get_to(c.fee_per_contract);
  j.at("limits").get_to(c.limits); j.at("scenarios").get_to(c.scenarios);
  added_field(j, "rules", c.rules); added_field(j, "guardrails", c.guardrails);
}
inline void to_json(Json& j, const Attribution& a) {
  j = Json{{"delta", a.delta}, {"gamma", a.gamma}, {"vega", a.vega}, {"theta", a.theta}, {"other", a.other}, {"costs", a.costs}};
  // Only a fallback is recorded, so parts the Greeks split keep their bytes.
  if (a.fallback) j["fallback"] = true;
}
inline void from_json(const Json& j, Attribution& a) {
  j.at("delta").get_to(a.delta); j.at("gamma").get_to(a.gamma); j.at("vega").get_to(a.vega);
  j.at("theta").get_to(a.theta); j.at("other").get_to(a.other); j.at("costs").get_to(a.costs);
  a.fallback = j.value("fallback", false);
}
inline void to_json(Json& j, const EvaluationDay& d) {
  j = Json{{"day", d.day}, {"open_equity", d.open_equity}, {"close_equity", d.close_equity}, {"peak", d.peak},
           {"floor", d.floor}, {"realised", d.realised}, {"qualifying", d.qualifying}, {"attribution", d.attribution},
           {"low_equity", d.low_equity}, {"high_equity", d.high_equity}, {"low_at", d.low_at}, {"high_at", d.high_at}};
  // Kept only when a rule reads them, so other days keep their bytes.
  if (d.executions != 0) j["executions"] = d.executions;
  if (d.locked != Reason::NONE) j["locked"] = d.locked;
}
inline void from_json(const Json& j, EvaluationDay& d) {
  j.at("day").get_to(d.day); j.at("open_equity").get_to(d.open_equity); j.at("close_equity").get_to(d.close_equity);
  j.at("peak").get_to(d.peak); j.at("floor").get_to(d.floor);
  added_field(j, "realised", d.realised); added_field(j, "qualifying", d.qualifying);
  added_field(j, "attribution", d.attribution);
  added_field(j, "low_equity", d.low_equity); added_field(j, "high_equity", d.high_equity);
  added_field(j, "low_at", d.low_at); added_field(j, "high_at", d.high_at);
  added_field(j, "executions", d.executions); added_field(j, "locked", d.locked);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ReviewTrade, id, pnl, held, closed, open_loss, offences)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(PayoutReviewOutcome, step, trades, forfeited)
inline void to_json(Json& j, const Payout& p) {
  j = Json{{"number", p.number}, {"time", p.time}, {"day", p.day}, {"amount", p.amount}, {"trader_share", p.trader_share},
           {"balance", p.balance}};
  // A review's outcome and a reset appear only when they happened, so other payouts keep their bytes.
  if (p.review) j["review"] = *p.review;
  if (p.removed != Money{}) j["removed"] = p.removed;
}
inline void from_json(const Json& j, Payout& p) {
  j.at("number").get_to(p.number); j.at("time").get_to(p.time); j.at("day").get_to(p.day);
  j.at("amount").get_to(p.amount); j.at("trader_share").get_to(p.trader_share); j.at("balance").get_to(p.balance);
  added_field(j, "review", p.review); added_field(j, "removed", p.removed);
}
/// A decision's code, unless its status implies it (a pass on the target, a
/// failure on the floor), as every decision recorded before codes does.
inline bool implied_code(EvaluationStatus status, Reason code) {
  return code == Reason::NONE || (status == EvaluationStatus::Passed && code == Reason::PROFIT_TARGET) ||
         (status == EvaluationStatus::Failed && code == Reason::DRAWDOWN_FLOOR);
}
inline Reason decision_code_of(EvaluationStatus status, Reason recorded) {
  if (recorded != Reason::NONE || status == EvaluationStatus::Active) return recorded;
  return status == EvaluationStatus::Passed ? Reason::PROFIT_TARGET : Reason::DRAWDOWN_FLOOR;
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SizeScale, day, old, size)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SizeScalingProgress, original, original_max_drawdown, original_daily_loss_limit,
    period_started, period_days, period_balance, period_size, payouts_at_start, history)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(BestTrade, id, pnl)
inline void to_json(Json& j, const Evaluation& e) {
  j = Json{{"attempt", e.attempt}, {"started", e.started}, {"starting_balance", e.starting_balance}, {"peak", e.peak},
           {"floor", e.floor}, {"status", e.status}, {"decided_at", e.decided_at}, {"decided_equity", e.decided_equity},
           {"decision", e.decision}, {"first_order", e.first_order}, {"first_fill", e.first_fill}, {"day", e.day},
           {"day_open_equity", e.day_open_equity}, {"day_close_equity", e.day_close_equity}, {"days", e.days},
           {"floor_locked", e.floor_locked}, {"day_open_realised", e.day_open_realised}, {"qualifying_days", e.qualifying_days},
           {"cycle_started", e.cycle_started}, {"payouts", e.payouts}, {"day_low_equity", e.day_low_equity},
           {"day_high_equity", e.day_high_equity}, {"day_low_at", e.day_low_at}, {"day_high_at", e.day_high_at},
           {"closest_floor", e.closest_floor}, {"closest_floor_at", e.closest_floor_at}};
  // The plan rules' own state appears only once they act, so other journals keep their bytes.
  if (!implied_code(e.status, e.decision_code)) j["decision_code"] = e.decision_code;
  if (e.day_lock != Reason::NONE) { j["day_lock"] = e.day_lock; j["day_locked_at"] = e.day_locked_at; }
  if (e.short_profit != Money{}) j["short_profit"] = e.short_profit;
  if (e.first_stock_fill != 1) j["first_stock_fill"] = e.first_stock_fill;
  if (e.first_stock_order != 1) j["first_stock_order"] = e.first_stock_order;
  if (e.closed_trades != 0) j["closed_trades"] = e.closed_trades;
  if (e.best_trade) j["best_trade"] = *e.best_trade;
  if (e.day_executions != 0) j["day_executions"] = e.day_executions;
  if (e.last_activity != 0) j["last_activity"] = e.last_activity;
  if (e.flat_time_day) j["flat_time_day"] = e.flat_time_day;
  if (e.flat_pending) j["flat_pending"] = true;
  if (e.size_scaling) j["size_scaling"] = *e.size_scaling;
  if (e.scaling_limit != 0) j["scaling_limit"] = e.scaling_limit;
  if (!e.holding_violations.empty()) j["holding_violations"] = e.holding_violations;
  if (!e.event_actions.empty()) j["event_actions"] = e.event_actions;
  if (e.event_checked != 0) j["event_checked"] = e.event_checked;
  if (e.day_close_balance) j["day_close_balance"] = *e.day_close_balance;
  if (e.day_open_floor) j["day_open_floor"] = *e.day_open_floor;
  if (!e.open_loss_symbols.empty()) j["open_loss_symbols"] = e.open_loss_symbols;
  if (!e.open_loss_trades.empty()) j["open_loss_trades"] = e.open_loss_trades;
  if (e.position_excess != Money{}) j["position_excess"] = e.position_excess;
  if (e.best_position) j["best_position"] = *e.best_position;
  if (!e.cycle_trades.empty()) j["cycle_trades"] = e.cycle_trades;
}
inline void from_json(const Json& j, Evaluation& e) {
  j.at("attempt").get_to(e.attempt); j.at("started").get_to(e.started); j.at("starting_balance").get_to(e.starting_balance);
  j.at("peak").get_to(e.peak); j.at("floor").get_to(e.floor); j.at("status").get_to(e.status);
  j.at("decided_at").get_to(e.decided_at); j.at("decided_equity").get_to(e.decided_equity); j.at("decision").get_to(e.decision);
  j.at("first_order").get_to(e.first_order); j.at("first_fill").get_to(e.first_fill); j.at("day").get_to(e.day);
  j.at("day_open_equity").get_to(e.day_open_equity); j.at("day_close_equity").get_to(e.day_close_equity); j.at("days").get_to(e.days);
  added_field(j, "floor_locked", e.floor_locked); added_field(j, "day_open_realised", e.day_open_realised);
  added_field(j, "qualifying_days", e.qualifying_days); added_field(j, "cycle_started", e.cycle_started);
  added_field(j, "payouts", e.payouts);
  added_field(j, "day_low_equity", e.day_low_equity); added_field(j, "day_high_equity", e.day_high_equity);
  added_field(j, "day_low_at", e.day_low_at); added_field(j, "day_high_at", e.day_high_at);
  added_field(j, "closest_floor", e.closest_floor); added_field(j, "closest_floor_at", e.closest_floor_at);
  added_field(j, "decision_code", e.decision_code);
  e.decision_code = decision_code_of(e.status, e.decision_code);
  added_field(j, "day_lock", e.day_lock); added_field(j, "day_locked_at", e.day_locked_at);
  added_field(j, "short_profit", e.short_profit); added_field(j, "first_stock_fill", e.first_stock_fill);
  added_field(j, "first_stock_order", e.first_stock_order);
  added_field(j, "closed_trades", e.closed_trades);
  added_field(j, "best_trade", e.best_trade);
  added_field(j, "day_executions", e.day_executions);
  added_field(j, "last_activity", e.last_activity);
  added_field(j, "flat_time_day", e.flat_time_day); added_field(j, "flat_pending", e.flat_pending);
  added_field(j, "scaling_limit", e.scaling_limit);
  added_field(j, "size_scaling", e.size_scaling);
  added_field(j, "holding_violations", e.holding_violations);
  added_field(j, "event_actions", e.event_actions); added_field(j, "event_checked", e.event_checked);
  added_field(j, "day_close_balance", e.day_close_balance);
  added_field(j, "day_open_floor", e.day_open_floor);
  added_field(j, "open_loss_symbols", e.open_loss_symbols); added_field(j, "open_loss_trades", e.open_loss_trades);
  added_field(j, "position_excess", e.position_excess); added_field(j, "best_position", e.best_position);
  added_field(j, "cycle_trades", e.cycle_trades);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AttemptFee, amount, kind)
inline void to_json(Json& j, const AttemptSummary& a) {
  j = Json{{"attempt", a.attempt}, {"plan", a.plan}, {"started", a.started}, {"ended", a.ended},
           {"starting_balance", a.starting_balance}, {"final_equity", a.final_equity}, {"status", a.status},
           {"decision", a.decision}, {"first_order", a.first_order}, {"first_fill", a.first_fill}};
  if (!implied_code(a.status, a.decision_code)) j["decision_code"] = a.decision_code;
  if (a.rules) j["rules"] = *a.rules;
  if (a.decided_at != 0) j["decided_at"] = a.decided_at;
  if (a.decided_equity) j["decided_equity"] = *a.decided_equity;
  if (a.peak) j["peak"] = *a.peak;
  if (a.floor) j["floor"] = *a.floor;
  if (a.fee_charged.amount != Money{}) j["fee_charged"] = a.fee_charged;
  if (a.payouts_received != Money{}) j["payouts_received"] = a.payouts_received;
  if (a.size_scaling) j["size_scaling"] = *a.size_scaling;
  if (a.first_stock_fill != 1) j["first_stock_fill"] = a.first_stock_fill;
}
inline void from_json(const Json& j, AttemptSummary& a) {
  j.at("attempt").get_to(a.attempt); j.at("plan").get_to(a.plan); j.at("started").get_to(a.started);
  j.at("ended").get_to(a.ended); j.at("starting_balance").get_to(a.starting_balance);
  j.at("final_equity").get_to(a.final_equity); j.at("status").get_to(a.status); j.at("decision").get_to(a.decision);
  j.at("first_order").get_to(a.first_order); j.at("first_fill").get_to(a.first_fill);
  added_field(j, "decision_code", a.decision_code);
  a.decision_code = decision_code_of(a.status, a.decision_code);
  added_field(j, "rules", a.rules); added_field(j, "decided_at", a.decided_at);
  added_field(j, "decided_equity", a.decided_equity);
  added_field(j, "peak", a.peak); added_field(j, "floor", a.floor);
  added_field(j, "fee_charged", a.fee_charged); added_field(j, "payouts_received", a.payouts_received);
  added_field(j, "size_scaling", a.size_scaling);
  added_field(j, "first_stock_fill", a.first_stock_fill);
}
inline void to_json(Json& j, const Closure& c) {
  j = Json{{"symbol", c.symbol}, {"quantity", c.quantity}, {"price", c.price}, {"time", c.time}, {"kind", c.kind},
           {"after_fill", c.after_fill}};
  if (c.fee != Money{}) j["fee"] = c.fee;
}
inline void from_json(const Json& j, Closure& c) {
  j.at("symbol").get_to(c.symbol); j.at("quantity").get_to(c.quantity); j.at("price").get_to(c.price);
  j.at("time").get_to(c.time); j.at("kind").get_to(c.kind); j.at("after_fill").get_to(c.after_fill);
  added_field(j, "fee", c.fee);
}
inline void to_json(Json& j, const StockFill& f) {
  j = Json{{"id", f.id}, {"symbol", f.symbol}, {"shares", f.shares}, {"price", f.price},
           {"time", f.time}, {"source", f.source}, {"option", f.option}};
  if (f.buying_power_after) j["buying_power_after"] = *f.buying_power_after;
  // Only a working order's fill names it, so every other fill keeps its bytes.
  if (f.stock_order != 0) j["stock_order"] = f.stock_order;
  if (f.split_numerator != 0) {
    j["split"] = Json{{"numerator", f.split_numerator}, {"denominator", f.split_denominator}, {"cash_in_lieu", f.cash_in_lieu}};
  }
}
inline void from_json(const Json& j, StockFill& f) {
  j.at("id").get_to(f.id); j.at("symbol").get_to(f.symbol); j.at("shares").get_to(f.shares);
  j.at("price").get_to(f.price); j.at("time").get_to(f.time); j.at("source").get_to(f.source);
  j.at("option").get_to(f.option); added_field(j, "buying_power_after", f.buying_power_after);
  added_field(j, "stock_order", f.stock_order);
  if (const auto split = j.find("split"); split != j.end()) {
    split->at("numerator").get_to(f.split_numerator); split->at("denominator").get_to(f.split_denominator);
    split->at("cash_in_lieu").get_to(f.cash_in_lieu);
  }
}
inline void to_json(Json& j, const Deliverable& d) {
  j = Json{{"shares", d.shares}};
  if (d.cash != Money{}) j["cash"] = d.cash;
}
inline void from_json(const Json& j, Deliverable& d) { j.at("shares").get_to(d.shares); added_field(j, "cash", d.cash); }
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(CorporateActionRecord, symbol, ex_date, numerator, denominator, shares_before, shares_after,
                                   cash_in_lieu, time, series)
inline void to_json(Json& j, const StockOrderRequest& r) {
  j = Json{{"client_order_id", r.client_order_id}, {"symbol", r.symbol}, {"side", r.side}, {"type", r.type},
           {"tif", r.tif}, {"shares", r.shares}};
  if (r.limit_price) j["limit_price"] = *r.limit_price;
  if (r.stop_price) j["stop_price"] = *r.stop_price;
  if (r.extended_hours) j["extended_hours"] = true;
  if (r.stop_loss) j["stop_loss"] = *r.stop_loss;
  if (r.take_profit) j["take_profit"] = *r.take_profit;
  if (!r.oco.empty()) j["oco"] = r.oco;
}
inline void from_json(const Json& j, StockOrderRequest& r) {
  j.at("client_order_id").get_to(r.client_order_id); j.at("symbol").get_to(r.symbol); j.at("side").get_to(r.side);
  j.at("type").get_to(r.type); j.at("tif").get_to(r.tif); j.at("shares").get_to(r.shares);
  added_field(j, "limit_price", r.limit_price); added_field(j, "stop_price", r.stop_price);
  added_field(j, "extended_hours", r.extended_hours); added_field(j, "stop_loss", r.stop_loss);
  added_field(j, "take_profit", r.take_profit); added_field(j, "oco", r.oco);
}
inline void to_json(Json& j, const StockOrder& o) {
  j = Json{{"id", o.id}, {"request", o.request}, {"status", o.status}, {"accepted_at", o.accepted_at},
           {"day_end", o.day_end}, {"reason", o.reason}, {"actor", o.actor}};
  if (o.triggered_at) j["triggered_at"] = o.triggered_at;
  if (o.ended_at) j["ended_at"] = o.ended_at;
  if (o.role != OrderRole::Normal) j["role"] = o.role;
  if (o.parent) j["parent"] = o.parent;
  if (o.oco) j["oco"] = o.oco;
  if (o.stop_loss) j["stop_loss"] = o.stop_loss;
  if (o.take_profit) j["take_profit"] = o.take_profit;
  if (o.stock_fill) j["stock_fill"] = o.stock_fill;
  if (o.filled_shares) { j["filled_shares"] = o.filled_shares; j["fill_price"] = o.fill_price; }
  if (o.submitted) j["submitted"] = *o.submitted;
}
inline void from_json(const Json& j, StockOrder& o) {
  j.at("id").get_to(o.id); j.at("request").get_to(o.request); j.at("status").get_to(o.status);
  j.at("accepted_at").get_to(o.accepted_at); j.at("day_end").get_to(o.day_end); j.at("reason").get_to(o.reason);
  j.at("actor").get_to(o.actor);
  added_field(j, "triggered_at", o.triggered_at); added_field(j, "ended_at", o.ended_at); added_field(j, "role", o.role);
  added_field(j, "parent", o.parent); added_field(j, "oco", o.oco); added_field(j, "stop_loss", o.stop_loss);
  added_field(j, "take_profit", o.take_profit); added_field(j, "stock_fill", o.stock_fill);
  added_field(j, "filled_shares", o.filled_shares); added_field(j, "fill_price", o.fill_price);
  added_field(j, "submitted", o.submitted);
}
inline void to_json(Json& j, const DividendPayment& d) {
  j = Json{{"symbol", d.symbol}, {"ex_date", d.ex_date}, {"per_share", d.per_share}, {"shares", d.shares},
           {"amount", d.amount}, {"time", d.time}};
  if (d.after_stock_fill) j["after_stock_fill"] = *d.after_stock_fill;
}
inline void from_json(const Json& j, DividendPayment& d) {
  j.at("symbol").get_to(d.symbol); j.at("ex_date").get_to(d.ex_date); j.at("per_share").get_to(d.per_share);
  j.at("shares").get_to(d.shares); j.at("amount").get_to(d.amount); j.at("time").get_to(d.time);
  added_field(j, "after_stock_fill", d.after_stock_fill);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ClosingPrint, price, time)
inline void to_json(Json& j, const Annotation& a) {
  j = Json{{"note", a.note}, {"tags", a.tags}, {"time", a.time}};
  if (!a.mistakes.empty()) j["mistakes"] = a.mistakes;
}
inline void from_json(const Json& j, Annotation& a) {
  j.at("note").get_to(a.note); j.at("tags").get_to(a.tags); j.at("time").get_to(a.time);
  added_field(j, "mistakes", a.mistakes);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(BuyingPower, available, reserved, short_requirement)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Position, contract, quantity, basis, realised, fees)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Account, cash, realised, fees)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(StockPosition, symbol, shares, basis, realised, fees)
inline void to_json(Json& j, const Ledger& l) {
  j = Json{{"account", l.account()}, {"positions", l.positions()}, {"stocks", l.stocks()}};
}
inline void from_json(const Json& j, Ledger& l) {
  std::map<std::string, StockPosition> stocks;
  added_field(j, "stocks", stocks);
  l = Ledger::restore(j.at("account").get<Account>(), j.at("positions").get<std::map<std::string, Position>>(), std::move(stocks));
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ExposureRange, delta_low, delta_high, vega_low, vega_high)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(RiskBucket, position, reachable, limits, delta_utilisation, vega_utilisation)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(RiskSnapshot, aggregate, underlyings, complete, daily_loss, kill_latched, kill_reason, limits_revision)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ScenarioCell, spot_percent, vol_points, pnl, clamped)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ScenarioGrid, cells, complete)
inline void to_json(Json& j, const MarkedPosition& p) {
  j = Json{{"position", p.position}, {"mark", p.mark}, {"mark_time", p.mark_time}, {"mark_age", p.mark_age},
           {"market_value", p.market_value}, {"unrealised", p.unrealised}, {"fresh", p.fresh},
           {"awaiting_settlement", p.awaiting_settlement}};
  // Older snapshots have neither; write them only when set.
  if (p.no_bid) j["no_bid"] = true;
  if (p.do_not_exercise) j["do_not_exercise"] = true;
  if (p.modelled_mark) j["modelled_mark"] = true;
}
inline void from_json(const Json& j, MarkedPosition& p) {
  j.at("position").get_to(p.position); j.at("mark").get_to(p.mark); j.at("mark_time").get_to(p.mark_time);
  j.at("mark_age").get_to(p.mark_age); j.at("market_value").get_to(p.market_value); j.at("unrealised").get_to(p.unrealised);
  j.at("fresh").get_to(p.fresh); j.at("awaiting_settlement").get_to(p.awaiting_settlement);
  added_field(j, "no_bid", p.no_bid); added_field(j, "do_not_exercise", p.do_not_exercise);
  added_field(j, "modelled_mark", p.modelled_mark);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(MarkedStock, position, mark, mark_time, market_value, unrealised, fresh)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(CashFlow, id, attempt, time, day, kind, symbol, amount, basis, rate_bps, days, client_id)
inline void to_json(Json& j, const TradingSnapshot& s) {
  j = Json{
      {"account_version", s.account_version}, {"time", s.time}, {"account", s.account},
      {"equity", s.equity}, {"start_of_day_equity", s.start_of_day_equity}, {"unrealised", s.unrealised},
      {"valuation_complete", s.valuation_complete}, {"journal_failed", s.journal_failed}, {"positions", s.positions},
      {"stocks", s.stocks}, {"open_orders", s.open_orders}, {"recent_orders", s.recent_orders},
      {"recent_fills", s.recent_fills}, {"risk", s.risk}, {"scenarios", s.scenarios},
      {"quality_flags", s.quality_flags}, {"evaluation", s.evaluation}, {"buying_power", s.buying_power},
      {"closures", s.closures}, {"attempts", s.attempts}, {"annotations", s.annotations},
      {"attribution", s.attribution}, {"attributions", s.attributions}, {"stock_fills", s.stock_fills},
      {"dividends", s.dividends}, {"closing_prints", s.closing_prints}, {"day_notes", s.day_notes},
      {"trade_reviews", s.trade_reviews}, {"strategy_reviews", s.strategy_reviews}, {"pending_limits", s.pending_limits},
      {"pending_guardrails", s.pending_guardrails}, {"guardrails", s.guardrails}, {"pending_applied_at", s.pending_applied_at},
      {"soft_floor", s.soft_floor}, {"trip_attributions", s.trip_attributions}, {"groups", s.groups},
      {"group_reviews", s.group_reviews}};
  if (!s.alerts.empty()) j["alerts"] = s.alerts;
  if (!s.cash_flows.empty()) j["cash_flows"] = s.cash_flows;
  if (!s.stock_orders.empty()) j["stock_orders"] = s.stock_orders;
  if (!s.deliverables.empty()) j["deliverables"] = s.deliverables;
  if (!s.corporate_actions.empty()) j["corporate_actions"] = s.corporate_actions;
  if (s.fee_charged.amount != Money{}) j["fee_charged"] = s.fee_charged;
}
inline void from_json(const Json& j, TradingSnapshot& s) {
  j.at("account_version").get_to(s.account_version); j.at("time").get_to(s.time); j.at("account").get_to(s.account);
  j.at("equity").get_to(s.equity); j.at("start_of_day_equity").get_to(s.start_of_day_equity);
  j.at("unrealised").get_to(s.unrealised); j.at("valuation_complete").get_to(s.valuation_complete);
  j.at("journal_failed").get_to(s.journal_failed); j.at("positions").get_to(s.positions);
  j.at("open_orders").get_to(s.open_orders); j.at("recent_orders").get_to(s.recent_orders);
  j.at("recent_fills").get_to(s.recent_fills); j.at("risk").get_to(s.risk); j.at("scenarios").get_to(s.scenarios);
  j.at("quality_flags").get_to(s.quality_flags);
  added_field(j, "evaluation", s.evaluation); added_field(j, "buying_power", s.buying_power);
  added_field(j, "closures", s.closures); added_field(j, "attempts", s.attempts);
  added_field(j, "annotations", s.annotations);
  added_field(j, "attribution", s.attribution); added_field(j, "attributions", s.attributions);
  added_field(j, "stocks", s.stocks); added_field(j, "stock_fills", s.stock_fills);
  added_field(j, "cash_flows", s.cash_flows);
  added_field(j, "stock_orders", s.stock_orders);
  added_field(j, "deliverables", s.deliverables); added_field(j, "corporate_actions", s.corporate_actions);
  added_field(j, "dividends", s.dividends); added_field(j, "closing_prints", s.closing_prints);
  added_field(j, "day_notes", s.day_notes); added_field(j, "trade_reviews", s.trade_reviews);
  added_field(j, "strategy_reviews", s.strategy_reviews);
  added_field(j, "pending_limits", s.pending_limits); added_field(j, "pending_guardrails", s.pending_guardrails);
  added_field(j, "guardrails", s.guardrails); added_field(j, "pending_applied_at", s.pending_applied_at);
  added_field(j, "soft_floor", s.soft_floor); added_field(j, "trip_attributions", s.trip_attributions);
  added_field(j, "groups", s.groups); added_field(j, "group_reviews", s.group_reviews);
  added_field(j, "alerts", s.alerts);
  added_field(j, "fee_charged", s.fee_charged);
}

namespace detail {
/// Stop stress only: what is normal for a contract's quotes, as exponential
/// averages (weight 1/8) of its spread and of the market time between its new
/// observations, over `samples` of them, and whether the latest one, measured
/// against the averages before it, was fast (see AccountRules::stop_stress_percent).
struct QuoteActivity {
  std::int64_t samples = 0;
  Money spread;
  Timestamp gap = 0;
  bool fast = false;
  bool operator==(const QuoteActivity&) const = default;
};
struct Book {
  QuoteObservation quote;
  // With impact enabled, negative budgets count contracts beyond displayed size.
  Quantity bid_left = 0;
  Quantity ask_left = 0;
  std::optional<QuoteActivity> activity = {};
};
struct Mark {
  Money price;
  Timestamp time = 0;
};
/// The account's alerts, and how many it has created: IDs are never reused.
struct AlertBook {
  std::uint64_t created = 0;
  std::vector<Alert> items;
};
/// Where a held position's current stretch at one size began: its size, mark
/// and, when valid, valuation. Today's P&L by Greek runs from here.
struct Reference {
  Quantity quantity = 0;
  Money mark;
  std::optional<Valuation> valuation;
};
/// Derived, never journaled: the lifecycles whose reviews can still change, kept
/// up to date as fills and closures are recorded (`fills` and `closures` of them
/// applied so far), and how many reviews are unfinished. update_reviews then costs
/// the open positions rather than every fill. Built on first use after a load.
struct Reviewing {
  bool ready = false;
  std::size_t fills = 0;
  std::size_t closures = 0;
  LifecycleBuilder builder;
  std::size_t unfinished = 0;
};
struct State {
  /// Derived, never journaled. Histories append; the shared group map also
  /// detects regrouping that changes values without changing its size.
  struct TradeObjectives {
    std::size_t fills, closures, stock_fills, dividends;
    std::uint64_t attempt, first_fill, first_stock_fill;
    SharedMap<std::string, std::string> groups;
    Timestamp cycle_started = 0;
    std::size_t open_loss_trades = 0;
  };
  std::optional<TradeObjectives> trade_objectives;
  std::string actor = "system"; ///< Transient command context, not persisted as account state.
  std::optional<OpeningRuleInputs> opening_rule_inputs; ///< Transient explicit fill inputs; recorded as events.
  bool compact_opening_rule_inputs = true; ///< Transient wire compatibility for recorded runs.
  bool exact_margin = true; ///< Transient allocation compatibility for recorded run drivers.
  /// Transient: strategy margin already solved for this account, shared by every copy
  /// a transaction, a preview or a what-if makes. Its answers are kept by all of their
  /// inputs, so a copy whose positions or marks differ solves its own; never journaled.
  std::shared_ptr<detail::MarginCache> margin_cache = std::make_shared<detail::MarginCache>();
  /// Transient compatibility: false for replay drivers 1–7, which keep their
  /// original fills, stops, walks and flatten closes (see set_revised_fills).
  bool revised_fills = true;
  /// Transient compatibility: false for replay drivers 1–8, which keep their original
  /// splits, dividends, financing and adjusted-series margin (see
  /// set_revised_corporate_actions).
  bool revised_corporate_actions = true;
  /// Transient compatibility: false for replay drivers 1–9, which keep their original
  /// share-order retries, OCO pairs and stop triggers (see set_revised_share_orders).
  bool revised_share_orders = true;
  /// Transient compatibility: false for replay drivers 1–10, which keep their original
  /// order and account upkeep (see set_revised_lifecycle).
  bool revised_lifecycle = true;
  /// Transient compatibility: false for replay drivers 1–11, whose resets kept where an
  /// attempt's stock fills start only for microscalping (see set_revised_share_attempts).
  bool revised_share_attempts = true;
  /// Transient compatibility: false for replay drivers 1–12, whose exact margin
  /// allocation had its older work budget (see set_revised_margin_budget).
  bool revised_margin_budget = true;
  /// Transient compatibility: false for replay drivers 1–13, whose closing orders could
  /// outlive the position they closed (see set_revised_closes).
  bool revised_closes = true;
  std::set<std::string> walked; ///< Transient symbols to match after this transaction's market is in place.
  SessionConfig config;
  Timestamp time = 0;
  std::uint64_t version = 0;
  std::uint64_t limits_revision = 1;
  Ledger ledger;
  Money start_equity;
  md::Date day;
  Contracts contracts;
  SharedMap<std::string, Book> books;
  SharedMap<std::string, Mark> marks;
  Valuations valuations;
  SharedVector<Order> orders;
  SharedVector<Fill> fills;
  /// Transient commission already charged in a trial fill, before it has a Fill.
  std::map<std::pair<OrderId, std::string>, Money> projected_commission;
  SharedSet<std::string> settled;
  bool kill = false;
  std::string kill_reason;
  /// Every trip, reset and release of the kill latch, oldest first.
  std::vector<KillChange> kill_history;
  Evaluation evaluation;
  std::optional<Limits> pending_limits;
  std::optional<Guardrails> pending_guardrails;
  GuardrailState guardrails;
  Timestamp pending_applied_at = 0;
  AttemptFee fee_charged;
  Money payouts_received; ///< Derived from payout events, including older attempts; never serialized.
  std::vector<AttemptSummary> attempts;
  SharedVector<SettlementRecord> settlements;  ///< Derived from transactions, never serialized as state.
  SharedVector<Closure> closures;
  SharedMap<std::string, Annotation> annotations;
  SharedMap<std::string, DayNote> day_notes;
  SharedMap<std::string, TradeReview> trade_reviews;
  SharedMap<std::string, TradeReview> strategy_reviews;
  /// The trade each round trip is in, by trade ID, where it is not its root's
  /// (see trade_group); and whole-trade reviews of trades with more than one entry.
  SharedMap<std::string, std::string> groups;
  SharedMap<std::string, TradeReview> group_reviews;
  /// The fills whose round trips have joined their trades: those recorded when an
  /// execution last opened one. A journal from before trades were grouped joins
  /// none of its earlier fills.
  std::uint64_t grouped = 0;
  /// Open stretches by held contract (or stock), and today's finished ones (and costs).
  std::map<std::string, Reference> references;
  std::map<std::string, Attribution> explained;
  /// The round trip each held contract or stock is in, by trade ID (an option's
  /// opening fill; "s" and the opening stock fill for shares), as lifecycles() and
  /// share_lifecycles() number them; and each round trip's P&L by Greek from its
  /// finished stretches and costs, kept across days.
  std::map<std::string, std::string> trips;
  SharedMap<std::string, Attribution> trip_attribution;
  /// The underlyings' latest prices, which mark and trade delivered shares.
  std::map<std::string, Mark> stock_marks;
  /// The latest values conditional triggers watch, by indicator_key. Entries are
  /// only replaced, never removed, and the field is journaled once it has one.
  std::map<std::string, Mark> indicators;
  /// Journaled once the account has created an alert, so other journals keep their bytes.
  AlertBook alerts;
  SharedVector<StockFill> stock_fills;
  /// Working share orders and their history; journaled once the account has one.
  SharedVector<StockOrder> stock_orders;
  /// Adjusted series' deliverables by padded OSI, and the splits applied; both
  /// journaled once the account has one.
  SharedMap<std::string, Deliverable> deliverables;
  SharedVector<CorporateActionRecord> corporate_actions;
  SharedMap<std::string, Timestamp> market_halts;
  SharedVector<CashFlow> cash_flows;
  SharedVector<DividendPayment> dividends;
  SharedMap<std::string, ClosingPrint> closing_prints;
  /// Derived, never journaled: the IDs of the orders open when the orders were
  /// last indexed, in ID order, and how many orders there were then. A closed
  /// order never reopens, so those still open and the orders placed since are
  /// every open order, and a scan for them costs the open orders, not the past.
  std::vector<OrderId> working;
  std::size_t indexed = 0;
  /// Derived, never journaled: the first order each client order ID named.
  SharedMap<std::string, OrderId> clients;
  /// Derived, never journaled: as `working` and `indexed` for the share orders. A share
  /// order that has ended never works again.
  std::vector<OrderId> stock_working;
  std::size_t stock_indexed = 0;
  /// Derived, never journaled: the first share order each client order ID named from
  /// evaluation.first_stock_order on, bracket exits aside; one before it names nothing.
  SharedMap<std::string, OrderId> stock_clients;
  /// Derived, never journaled: see Reviewing.
  Reviewing reviewing;
  /// Transient, never journaled: the settlement reference of each contract settled
  /// by the transaction in progress, the underlying's price for the last review
  /// sample of the round trip it closed. update_reviews consumes and clears it.
  std::map<std::string, Money> settling;
  /// Longs the trader instructed not to exercise at expiry, by symbol.
  SharedSet<std::string> do_not_exercise;
};
/// The open orders' IDs, in ID order.
inline std::vector<OrderId> open_ids(const State& s) {
  std::vector<OrderId> ids;
  for (const auto id : s.working)
    if (id <= s.orders.size() && s.orders[id - 1].open()) ids.push_back(id);
  for (auto i = s.indexed; i < s.orders.size(); ++i)
    if (s.orders[i].open()) ids.push_back(static_cast<OrderId>(i + 1));
  return ids;
}
/// The open share orders' IDs, in ID order.
inline std::vector<OrderId> open_stock_ids(const State& s) {
  std::vector<OrderId> ids;
  for (const auto id : s.stock_working)
    if (id <= s.stock_orders.size() && s.stock_orders[id - 1].open()) ids.push_back(id);
  for (auto i = s.stock_indexed; i < s.stock_orders.size(); ++i)
    if (s.stock_orders[i].open()) ids.push_back(static_cast<OrderId>(i + 1));
  return ids;
}
inline void reindex(State& s) {
  s.working = open_ids(s);
  s.indexed = s.orders.size();
  s.stock_working = open_stock_ids(s);
  s.stock_indexed = s.stock_orders.size();
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(QuoteActivity, samples, spread, gap, fast)
inline void to_json(Json& j, const Book& b) {
  j = Json{{"quote", b.quote}, {"bid_left", b.bid_left}, {"ask_left", b.ask_left}};
  // Kept only while stop stress measures it, so other books keep their bytes.
  if (b.activity) j["activity"] = *b.activity;
}
inline void from_json(const Json& j, Book& b) {
  j.at("quote").get_to(b.quote); j.at("bid_left").get_to(b.bid_left); j.at("ask_left").get_to(b.ask_left);
  added_field(j, "activity", b.activity);
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Mark, price, time)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Reference, quantity, mark, valuation)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AlertBook, created, items)
/// Every journaled field of State, once: its JSON writer and the journal's
/// change finder (state_change) both come from this list.
#define OPENPORT_STATE_FIELDS(X) \
  X(config) X(time) X(version) X(limits_revision) X(ledger) X(start_equity) X(day) X(contracts) X(books) \
  X(marks) X(valuations) X(orders) X(fills) X(settled) X(kill) X(kill_reason) X(kill_history) X(evaluation) X(attempts) \
  X(closures) X(annotations) X(references) X(explained) X(stock_marks) X(stock_fills) X(dividends) \
  X(closing_prints) X(day_notes) X(trade_reviews) X(strategy_reviews) X(pending_limits) \
  X(pending_guardrails) X(guardrails) X(pending_applied_at) X(trips) X(trip_attribution) X(groups) X(group_reviews) X(grouped)
inline void to_json(Json& j, const State& s) {
#define OPENPORT_STATE_TO(field) j[#field] = s.field;
  OPENPORT_STATE_FIELDS(OPENPORT_STATE_TO)
#undef OPENPORT_STATE_TO
  // Written once used, so accounts that never give an instruction keep their bytes.
  if (!s.do_not_exercise.empty()) j["do_not_exercise"] = s.do_not_exercise;
  // Absent until a conditional trigger first reads one, so other journals keep their bytes.
  if (!s.indicators.empty()) j["indicators"] = s.indicators;
  if (s.alerts.created > 0) j["alerts"] = s.alerts;
  if (!s.market_halts.empty()) j["market_halts"] = s.market_halts;
  if (!s.cash_flows.empty()) j["cash_flows"] = s.cash_flows;
  if (!s.stock_orders.empty()) j["stock_orders"] = s.stock_orders;
  if (!s.deliverables.empty()) j["deliverables"] = s.deliverables;
  if (!s.corporate_actions.empty()) j["corporate_actions"] = s.corporate_actions;
  if (s.fee_charged.amount != Money{}) j["fee_charged"] = s.fee_charged;
}
inline void from_json(const Json& j, State& s) {
  s.trade_objectives.reset();
  added_field(j, "market_halts", s.market_halts);
  j.at("config").get_to(s.config); j.at("time").get_to(s.time); j.at("version").get_to(s.version);
  j.at("limits_revision").get_to(s.limits_revision); j.at("ledger").get_to(s.ledger);
  j.at("start_equity").get_to(s.start_equity); j.at("day").get_to(s.day); j.at("contracts").get_to(s.contracts);
  j.at("books").get_to(s.books); j.at("marks").get_to(s.marks); j.at("valuations").get_to(s.valuations);
  j.at("orders").get_to(s.orders); j.at("fills").get_to(s.fills); j.at("settled").get_to(s.settled);
  j.at("kill").get_to(s.kill); j.at("kill_reason").get_to(s.kill_reason);
  added_field(j, "kill_history", s.kill_history);
  added_field(j, "evaluation", s.evaluation); added_field(j, "attempts", s.attempts);
  added_field(j, "closures", s.closures); added_field(j, "annotations", s.annotations);
  added_field(j, "references", s.references); added_field(j, "explained", s.explained);
  added_field(j, "stock_marks", s.stock_marks); added_field(j, "stock_fills", s.stock_fills);
  added_field(j, "cash_flows", s.cash_flows);
  added_field(j, "stock_orders", s.stock_orders);
  added_field(j, "deliverables", s.deliverables);
  added_field(j, "corporate_actions", s.corporate_actions);
  added_field(j, "dividends", s.dividends); added_field(j, "closing_prints", s.closing_prints);
  added_field(j, "day_notes", s.day_notes); added_field(j, "trade_reviews", s.trade_reviews);
  added_field(j, "strategy_reviews", s.strategy_reviews);
  added_field(j, "pending_limits", s.pending_limits); added_field(j, "pending_guardrails", s.pending_guardrails);
  added_field(j, "guardrails", s.guardrails); added_field(j, "pending_applied_at", s.pending_applied_at);
  added_field(j, "indicators", s.indicators);
  added_field(j, "alerts", s.alerts);
  added_field(j, "fee_charged", s.fee_charged);
  added_field(j, "do_not_exercise", s.do_not_exercise);
  added_field(j, "trips", s.trips); added_field(j, "trip_attribution", s.trip_attribution);
  added_field(j, "groups", s.groups); added_field(j, "group_reviews", s.group_reviews);
  s.grouped = s.fills.size();
  added_field(j, "grouped", s.grouped);
  s.working.clear();
  s.indexed = 0;
  s.stock_working.clear();
  s.stock_indexed = 0;
  reindex(s);
  s.stock_clients.clear();
  for (const auto& order : s.stock_orders)
    if (!order.exit() && order.id >= s.evaluation.first_stock_order) s.stock_clients.emplace(order.request.client_order_id, order.id);
  // Each client order ID names the first order that used it in the latest attempt
  // that did, as add_order kept it.
  s.clients.clear();
  std::vector<OrderId> starts;
  for (const auto& attempt : s.attempts) starts.push_back(attempt.first_order);
  starts.push_back(s.evaluation.first_order);
  for (const auto& order : s.orders) {
    const auto later = std::upper_bound(starts.begin(), starts.end(), order.id);
    const OrderId start = later == starts.begin() ? 0 : *(later - 1);
    const auto& key = order.request.client_order_id;
    if (const auto first = s.clients.find(key); first == s.clients.end() || first->second < start) s.clients[key] = order.id;
  }
  s.reviewing = {};
  s.settling.clear();
}
}  // namespace detail
}  // namespace openport::trading
