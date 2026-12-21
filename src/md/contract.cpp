#include "openport/md/contract.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace openport::md {
namespace {

using pricing::ExerciseStyle;

struct IndexRoot {
  std::string_view root;
  std::string_view underlying;
  Settlement settlement;
  ExerciseStyle style = ExerciseStyle::European;
};

// Cash-settled index roots. Cboe specifies closing settlement for both OEX and
// XEO; OEX allows early exercise, while XEO is European-style.
// https://www.cboe.com/tradable_products/sp_100/sp_100_options/oex_specifications
// https://www.cboe.com/tradable_products/sp_100/sp_100_options/xeo_specifications
constexpr std::array<IndexRoot, 14> kIndexRoots{{
    {"SPX", "SPX", Settlement::AM},
    {"SPXW", "SPX", Settlement::PM},
    {"XSP", "XSP", Settlement::PM},
    {"NDX", "NDX", Settlement::AM},
    {"NDXP", "NDX", Settlement::PM},
    {"XND", "XND", Settlement::PM},
    {"RUT", "RUT", Settlement::AM},
    {"RUTW", "RUT", Settlement::PM},
    {"MRUT", "MRUT", Settlement::PM},
    {"VIX", "VIX", Settlement::AM},
    {"VIXW", "VIX", Settlement::AM},
    {"DJX", "DJX", Settlement::AM},
    {"OEX", "OEX", Settlement::PM, ExerciseStyle::American},
    {"XEO", "OEX", Settlement::PM},
}};

// ETFs whose options trade until 16:15 ET, sorted. Expiring series trade until
// then too; only the cash-settled index series stop at 16:00 on their last day.
// https://www.nasdaqtrader.com/Trader.aspx?id=optionshours (September 2026)
constexpr std::array<std::string_view, 62> kLateCloseEtfs{{
    "DBA", "DBB", "DBC", "DBO", "DIA", "DRAM", "EEM", "EFA", "EWY", "EWZ", "FXI", "GLD", "HYG", "IBIT", "IEF", "IVV",
    "IWM", "IWN", "IWO", "IYR", "KBE", "KRE", "KWEB", "LQD", "MDY", "MOO", "OEF", "QQQ", "RSP", "SLV", "SMH", "SOXL",
    "SOXX", "SPY", "SVIX", "SVXY", "TIP", "TLT", "UNG", "UUP", "UVIX", "UVXY", "VIXM", "VIXY", "VOO", "VXX", "VXZ",
    "XHB", "XLB", "XLC", "XLE", "XLF", "XLI", "XLK", "XLP", "XLRE", "XLU", "XLV", "XLY", "XME", "XOP", "XRT",
}};
static_assert(std::is_sorted(kLateCloseEtfs.begin(), kLateCloseEtfs.end()));

}  // namespace

bool is_index_underlying(std::string_view underlying) {
  for (const IndexRoot& index : kIndexRoots) {
    if (index.underlying == underlying) return true;
  }
  return false;
}

bool is_broad_index(std::string_view underlying) {
  return underlying != "VIX" && is_index_underlying(underlying);
}

bool is_late_close_underlying(std::string_view underlying) {
  return is_index_underlying(underlying) ||
         std::binary_search(kLateCloseEtfs.begin(), kLateCloseEtfs.end(), underlying);
}

std::vector<std::string> option_roots(std::string_view underlying) {
  std::vector<std::string> roots;
  for (const IndexRoot& index : kIndexRoots) {
    if (index.underlying == underlying) roots.emplace_back(index.root);
  }
  if (roots.empty()) roots.emplace_back(underlying);
  return roots;
}

RootConventions conventions_for_root(std::string_view root) {
  for (const IndexRoot& index : kIndexRoots) {
    if (index.root == root) {
      return {std::string(index.underlying), index.style, index.settlement};
    }
  }
  // Equity and ETF options; adjusted contracts carry a trailing digit ("SPY1").
  std::string_view underlying = root;
  while (underlying.size() > 1 && std::isdigit(static_cast<unsigned char>(underlying.back()))) {
    underlying.remove_suffix(1);
  }
  return {std::string(underlying), ExerciseStyle::American, Settlement::PM, underlying == root};
}

std::string OptionContract::osi_symbol() const {
  char buffer[32];
  const auto strike_thousandths = static_cast<long long>(std::llround(strike * 1000.0));
  std::snprintf(buffer, sizeof buffer, "%-6s%02d%02d%02d%c%08lld", root.c_str(), expiry.year % 100,
                expiry.month, expiry.day, type == pricing::OptionType::Call ? 'C' : 'P',
                strike_thousandths);
  return buffer;
}

Timestamp OptionContract::expiry_time() const noexcept {
  if (settlement == Settlement::AM) return new_york_to_utc(expiry, 9, 30);
  const bool late = !is_index_underlying(underlying) && is_late_close_underlying(underlying);
  return new_york_to_utc(expiry, regular_close_hour(expiry), late ? 15 : 0);
}

Timestamp OptionContract::last_trade_time() const noexcept {
  if (settlement != Settlement::AM) return expiry_time();
  // Every AM-settled root is an index root, whose regular session ends at :15.
  const auto day = previous_business_day(expiry);
  return new_york_to_utc(day, regular_close_hour(day), 15);
}

std::optional<OptionContract> parse_osi(std::string_view symbol) {
  // The last 15 characters are always YYMMDD + C/P + 8-digit strike.
  if (symbol.size() < 16) return std::nullopt;
  const std::string_view tail = symbol.substr(symbol.size() - 15);
  std::string_view root = symbol.substr(0, symbol.size() - 15);
  while (!root.empty() && root.back() == ' ') root.remove_suffix(1);
  if (root.empty() || root.size() > 6) return std::nullopt;
  for (char c : root) {
    if (!std::isalnum(static_cast<unsigned char>(c))) return std::nullopt;
  }

  auto digits = [&](std::size_t pos, std::size_t len, long long& out) {
    out = 0;
    for (std::size_t i = pos; i < pos + len; ++i) {
      if (!std::isdigit(static_cast<unsigned char>(tail[i]))) return false;
      out = out * 10 + (tail[i] - '0');
    }
    return true;
  };
  long long yy = 0, mm = 0, dd = 0, strike = 0;
  if (!digits(0, 2, yy) || !digits(2, 2, mm) || !digits(4, 2, dd) || !digits(7, 8, strike)) {
    return std::nullopt;
  }
  if (!valid_date({2000 + static_cast<int>(yy), static_cast<int>(mm), static_cast<int>(dd)}))
    return std::nullopt;
  const char right = tail[6];
  if (right != 'C' && right != 'P') return std::nullopt;

  OptionContract contract;
  contract.root = std::string(root);
  const RootConventions conventions = conventions_for_root(root);
  contract.underlying = conventions.underlying;
  contract.style = conventions.style;
  contract.settlement = conventions.settlement;
  contract.standard = conventions.standard;
  contract.expiry = Date{2000 + static_cast<int>(yy), static_cast<int>(mm), static_cast<int>(dd)};
  contract.strike = static_cast<double>(strike) / 1000.0;
  contract.type = right == 'C' ? pricing::OptionType::Call : pricing::OptionType::Put;
  return contract;
}

}  // namespace openport::md
