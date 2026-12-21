#pragma once

#include <algorithm>
#include <cmath>

#include "openport/md/time.hpp"

namespace openport::md {

/// One OHLC price bar of an underlying. `start` is the instant the bar opens, in
/// market-data time: a minute bar covers [start, start + 1 min), and a daily bar
/// starts at its session's 09:30 ET open.
struct Bar {
  Timestamp start = 0;
  double open = 0.0;
  double high = 0.0;
  double low = 0.0;
  double close = 0.0;

  friend bool operator==(const Bar&, const Bar&) = default;
};

/// Finite, positive prices whose high and low bracket the open and close.
[[nodiscard]] inline bool valid_bar(const Bar& bar) noexcept {
  return std::isfinite(bar.open) && std::isfinite(bar.high) && std::isfinite(bar.low) &&
         std::isfinite(bar.close) && bar.low > 0.0 && bar.low <= std::min(bar.open, bar.close) &&
         bar.high >= std::max(bar.open, bar.close);
}

/// Whether the price from `earlier`'s close to `later`'s open (its close, without a valid
/// open) changed by a whole split ratio, n-for-1 or 1-for-n, within 5%. No split is
/// declared at this point (a declared one has been taken out of the bars), so it is a
/// split nobody told us of or, rarely, a stock that halved overnight: either way the
/// change is no return to measure a volatility, a beta or a loss from. Not for a cash
/// index, which cannot split: VIX can double overnight, and that move is real.
[[nodiscard]] inline bool suspected_split(const Bar& earlier, const Bar& later) noexcept {
  const double price = valid_bar(later) ? later.open : later.close;
  if (!std::isfinite(earlier.close) || !std::isfinite(price) || !(earlier.close > 0) || !(price > 0)) return false;
  const double ratio = std::max(earlier.close / price, price / earlier.close);
  const double whole = std::round(ratio);
  return whole >= 2 && std::abs(ratio / whole - 1) <= 0.05;
}

}  // namespace openport::md
