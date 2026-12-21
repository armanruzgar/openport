#pragma once

#include <algorithm>
#include <chrono>
#include <deque>
#include <stdexcept>

#include "openport/md/time.hpp"

namespace openport::providers {

/// A rolling request limit for a REST API: at most `limit` requests in any
/// `window`, and an exponential backoff after the server throttles. Operational
/// clock, independent of market time.
class RequestBudget {
 public:
  RequestBudget(int limit, md::Timestamp window) : limit_(limit), window_(window) {
    if (limit_ < 1 || window_ <= 0) throw std::invalid_argument("request budget must be positive");
  }

  [[nodiscard]] int limit() const noexcept { return limit_; }
  [[nodiscard]] md::Timestamp window() const noexcept { return window_; }

  /// How long to wait before the next request may be sent.
  [[nodiscard]] std::chrono::milliseconds wait(md::Timestamp now) {
    while (!sent_.empty() && sent_.front() <= now - window_) sent_.pop_front();
    auto due = blocked_until_;
    if (sent_.size() >= static_cast<std::size_t>(limit_)) due = std::max(due, sent_.front() + window_);
    return milliseconds_up(due - now);
  }

  void sent(md::Timestamp now) { sent_.push_back(now); }

  /// The server refused a request for its rate: wait Retry-After when given, and
  /// back off 2, 4, 8... seconds, never less than one window and at most five minutes.
  void throttled(md::Timestamp now, std::chrono::seconds retry_after = std::chrono::seconds(0)) {
    failures_ = std::min(failures_ + 1, 8);
    auto delay = std::max<md::Timestamp>(window_, std::min<md::Timestamp>(300 * md::kNanosPerSecond,
                                         (md::Timestamp{1} << failures_) * md::kNanosPerSecond));
    if (retry_after.count() > 0 && retry_after.count() <= 3600)
      delay = std::max<md::Timestamp>(delay, retry_after.count() * md::kNanosPerSecond);
    blocked_until_ = std::max(blocked_until_, now + delay);
  }

  void succeeded() { failures_ = 0; }

  /// The shortest whole-second poll interval that keeps a cycle of `requests` in budget.
  [[nodiscard]] std::chrono::seconds interval(std::size_t requests) const {
    const auto nanos = static_cast<md::Timestamp>(requests) * window_ / limit_;
    return std::chrono::seconds(std::max<md::Timestamp>(1, (nanos + md::kNanosPerSecond - 1) / md::kNanosPerSecond));
  }

 private:
  static std::chrono::milliseconds milliseconds_up(md::Timestamp value) {
    constexpr md::Timestamp kNanosPerMillisecond = 1'000'000;
    return std::chrono::milliseconds(value <= 0 ? 0 : 1 + (value - 1) / kNanosPerMillisecond);
  }

  int limit_;
  md::Timestamp window_;
  int failures_ = 0;
  md::Timestamp blocked_until_ = 0;
  std::deque<md::Timestamp> sent_;
};

/// The wait after a server refuses a client's requests: `first`, then double on each
/// refusal in a row, at most 30 minutes, so a host that blocks the client is not
/// hammered. A longer Retry-After is honoured, up to a day. One source of one symbol
/// each; operational clock, as RequestBudget.
class RefusalBackoff {
 public:
  static constexpr std::chrono::seconds kLongest{30 * 60};

  /// 403 (this client is not served) and 429 (it asks too often).
  [[nodiscard]] static constexpr bool refusal(int status) noexcept { return status == 403 || status == 429; }

  /// `status` is the HTTP status of the refusal, or 200 for an answer without the data.
  void refused(md::Timestamp now, std::chrono::seconds first, int status,
               std::chrono::seconds retry_after = std::chrono::seconds(0)) {
    wait_ = std::min(kLongest, wait_.count() > 0 ? 2 * wait_ : std::max(first, std::chrono::seconds(1)));
    status_ = status;
    until_ = now + std::max(wait_, std::min(retry_after, std::chrono::seconds(24 * 3600))).count() * md::kNanosPerSecond;
  }
  void succeeded() noexcept { *this = {}; }

  [[nodiscard]] bool waiting(md::Timestamp now) const noexcept { return now < until_; }
  [[nodiscard]] md::Timestamp until() const noexcept { return until_; }
  /// The HTTP status that refuses this client now, or 0.
  [[nodiscard]] int refusing() const noexcept { return refusal(status_) ? status_ : 0; }

 private:
  std::chrono::seconds wait_{0};
  md::Timestamp until_ = 0;
  int status_ = 0;
};

}  // namespace openport::providers
