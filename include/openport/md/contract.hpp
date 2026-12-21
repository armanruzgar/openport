#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "openport/md/time.hpp"
#include "openport/pricing/binomial.hpp"
#include "openport/pricing/option.hpp"

namespace openport::md {

/// When a contract's settlement value is fixed: on the opening print of expiry day
/// (AM, e.g. monthly SPX) or on the close (PM, e.g. SPXW and equity options).
enum class Settlement : std::uint8_t { AM, PM };

/// A listed option, identified the way the Options Clearing Corporation does.
struct OptionContract {
  std::string root;        ///< OCC root, e.g. "SPXW"
  std::string underlying;  ///< e.g. "SPX"
  Date expiry;
  double strike = 0.0;
  pricing::OptionType type = pricing::OptionType::Call;
  pricing::ExerciseStyle style = pricing::ExerciseStyle::American;
  Settlement settlement = Settlement::PM;
  double multiplier = 100.0;
  bool standard = true;  ///< false for adjusted deliverables that vanilla analytics cannot price

  /// 21-character OSI symbol: root padded to six, YYMMDD, C or P, then the strike
  /// times 1000 in eight digits. For example "SPXW  261005P07405000".
  [[nodiscard]] std::string osi_symbol() const;

  /// The instant time value runs out: 09:30 New York for AM-settled contracts;
  /// for PM-settled ones the last trade, 16:00 (13:00 on a published early-close
  /// date), or 16:15 (13:15) for ETF options that trade a quarter hour past the
  /// close. Those still settle on the 16:00 closing price.
  [[nodiscard]] Timestamp expiry_time() const noexcept;
  /// When trading ends: the expiry for PM-settled contracts; AM-settled ones
  /// stop at the regular close (16:15 ET, 13:15 on an early-close day) of the
  /// business day before expiry, so no curb or overnight session trades them.
  [[nodiscard]] Timestamp last_trade_time() const noexcept;
};

/// Exercise and settlement conventions implied by an OCC root.
struct RootConventions {
  std::string underlying;
  pricing::ExerciseStyle style = pricing::ExerciseStyle::American;
  Settlement settlement = Settlement::PM;
  bool standard = true;
};

/// Index roots have their own exercise style and AM/PM settlement. Every other
/// root is treated as an American equity
/// option on the root without any adjustment digits ("SPY1" -> "SPY").
[[nodiscard]] RootConventions conventions_for_root(std::string_view root);

/// True for cash-settled index underlyings (SPX, NDX, RUT, VIX, ...). Providers
/// often name these differently from stocks: "_SPX" at Cboe, "I:SPX" at Massive.
[[nodiscard]] bool is_index_underlying(std::string_view underlying);

/// True for the index underlyings above that are broad-based stock indexes, whose
/// options margin rules treat apart from single stocks: all of them but VIX, a
/// volatility index.
[[nodiscard]] bool is_broad_index(std::string_view underlying);

/// True where options trade until 16:15 ET (13:15 on an early-close day), a
/// quarter hour past the equity close: every index above and a list of ETFs,
/// SPY, QQQ, IWM and DIA among them.
[[nodiscard]] bool is_late_close_underlying(std::string_view underlying);

/// Every OCC root an underlying's options trade under: SPX -> {"SPX", "SPXW"},
/// SPY -> {"SPY"}.
[[nodiscard]] std::vector<std::string> option_roots(std::string_view underlying);

/// Parses an OSI symbol, padded ("SPXW  261005P07405000") or compact
/// ("SPXW261005P07405000"). Returns nullopt for anything malformed.
[[nodiscard]] std::optional<OptionContract> parse_osi(std::string_view symbol);

}  // namespace openport::md
