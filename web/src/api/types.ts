// Shapes of openportd's JSON API. Numbers the engine could not compute are null.
import type { Money, TailRisk, TradingStatus } from "./trading-types"

export type Num = number | null

export type FeedState = "connecting" | "live" | "delayed" | "stale" | "error" | "stopped"

export interface ProviderInfo {
  name: string
  /** Generated prices, not market data: the demo market. Absent on older servers. */
  simulated?: boolean
  realtime: boolean
  realtime_plan_dependent?: boolean | null
  delay_seconds: number
  poll_interval_seconds?: Num
  trades: boolean
  open_interest: boolean
  vendor_greeks: boolean
  /** The feed delivers premarket and after-hours underlying prints. Absent on older servers. */
  extended_hours_prints?: boolean
  /** The backup feed behind --fallback-provider; null without one, absent on older servers. */
  fallback?: FallbackInfo | null
}

export interface FallbackInfo {
  primary: string
  backup: string
  after_seconds: number
}

export interface EngineMetrics {
  events_per_second: Num
  analytics_ms: Num
  contracts: number
  nonstandard_contracts?: Num
  queue_depth?: Num
  coalesced_events?: Num
  dropped_events?: Num
  overloaded?: boolean | null
}

export interface EngineInfo extends EngineMetrics {
  events: number
  uptime_seconds: number
}

export interface UnderlyingSnapshot {
  symbol: string
  spot: Num
  as_of: string | null
  version: number
  session?: TradingSession | null
  paper?: PaperAcceptance | null
  has_tradable_contracts?: boolean
  state?: FeedState | null
  message?: string | null
  last_success?: string | null
  last_error?: string | null
  last_error_time?: string | null
  /** The feed supplying it when a fallback is configured; null otherwise. */
  feed?: string | null
  /** True while the backup feed supplies it. */
  fallback?: boolean
}

export interface UnderlyingStatus extends UnderlyingSnapshot {
  expiries: number
  options: number
}

export interface TradingSession {
  name: "regular" | "curb" | "global" | "closed"
  open: boolean
  note: string
}

export interface PaperAcceptance {
  accepting: boolean
  reason: string | null
  message: string | null
  /** The session new orders enter, by the market-data clock; null before any data. */
  session?: TradingSession["name"] | null
}

export interface MarketSession {
  open: boolean
  note: string
  next_open: string | null
}

/** One paper account, as status and ticks list them. */
export interface AccountBrief { damaged?: import("./trading-types").AccountDamage | null; journal_size?: import("./trading-types").JournalSize; id: string; name: string; trading: TradingStatus; sandbox_idle_seconds?: number }

export interface MarketHalt {
  underlying?: string
  simulated?: boolean
  level: number
  start: string
  end: string
  reference: number
  price: number
  active: boolean
}

export interface CircuitBreaker {
  inactive_reason?: "MISSING_PREVIOUS_CLOSE" | null
  symbol: string
  day: string | null
  previous_close: { date: string; price: number } | null
  level: number
  halts: MarketHalt[]
  market_time: string | null
  active: boolean
  error: string | null
}

export interface TokenStatus {
  loaded_at: string
  count: number
}
export interface TokenReloadResponse extends TokenStatus {
  names: string[]
}
export interface BuildInfo {
  revision: string
  compiler: string
  platform: string
}
export interface Status {
  tokens?: TokenStatus
  sandboxes?: { enabled: boolean; idle_seconds: number }
  /** Running openportd version; absent on older servers. */
  version?: string
  build?: BuildInfo
  notifications?: NotificationStatus
  series?: { enabled: boolean; directory?: string | null; rows_today: number; last_write: string | null; last_error: string | null }
  trading?: TradingStatus | null
  /** Every paper account, the main one first; absent on older servers. */
  accounts?: AccountBrief[] | null
  provider: ProviderInfo
  feed: { state: FeedState; message: string; updated: string | null }
  underlyings: UnderlyingStatus[]
  engine: EngineInfo
  market?: MarketSession | null
  circuit_breaker?: CircuitBreaker | null
}

export type NotificationEvent = "fill" | "order_state" | "order_rejected" | "floor" | "rule_trip" | "assignment" | "exercise" | "playbook_ready" | "feed_stalled" | "alert"
export interface NotificationChannel {
  id: string
  type: "webhook" | "discord" | "telegram" | "ntfy"
  enabled: boolean
  events: NotificationEvent[]
  floor_distance: Money
  delivered: number
  failures: number
  dropped: number
  last_attempt: string | null
  last_delivery: string | null
  last_error: string | null
}
export interface NotificationStatus {
  /** Forwarding and management are available on this source; channels may still be configured when false. */
  enabled: boolean
  /** Operator's server-config opt-in for demo/replay forwarding; absent on older servers. */
  include_simulated?: boolean
  queue_depth: number
  queue_capacity: number
  dropped: number
  /** Public channel settings and shared counters, independent of this source's forwarding availability. */
  channels: NotificationChannel[]
}
/** GET /api/underlyings: what the live server carries and whether that can change while it runs. */
export interface UnderlyingSubscription {
  underlyings: string[]
  /** Those it started with (--symbols): fixed until a restart. */
  configured: string[]
  /** Those added while it runs, oldest first; gone after a restart. */
  added: string[]
  live: boolean
  /** Why the underlyings cannot change, when live is false. */
  reason: string | null
  limit: number
  /** What a subscribe or unsubscribe did. */
  message?: string
}
/** An event the server kept: the event stream's message plus when the server published it. */
export interface NotificationHistoryEvent {
  type: "event"
  version: 1
  sequence: string
  /** A NotificationEvent kind; later servers may add kinds. */
  event: string
  /** Empty for the feed's own events (feed_stalled). */
  account: string
  source: "live" | "replay"
  run_id: string | null
  market_time: string | null
  simulated: true
  message: string
  details: Record<string, unknown>
  /** The server's clock when it published the event, not a market time. */
  received: string
}
/** GET /api/notifications/history: what the server kept of an account's notifications, oldest first. */
export interface NotificationHistory {
  account: string
  source: "live" | "replay"
  capacity: number
  sequence: string
  events: NotificationHistoryEvent[]
}

export type SpotSource = "quote" | "parity" | null

export interface Coverage {
  options: Num
  quoted: Num
  priced: Num
  open_interest: Num
  /** Contracts with current-session volume; absent on older servers. */
  volume?: Num
}

export interface Expiry {
  id: string
  expiry: string
  settlement: "AM" | "PM"
  expiry_time: string
  last_trade?: string
  auto_close?: string
  days: Num
  forward: Num
  discount: Num
  rate: Num
  rate_fitted: boolean
  /** Standard error of a rate fitted on this expiry's own strikes; null when it was not. Absent from older servers. */
  rate_stderr?: Num
  rate_source?: "parity" | "term" | "curve" | "assumed" | null
  rate_curve_symbol?: string | null
  deamericanized?: boolean | null
  /** Model that removed the early exercise premium; null when none was removed. */
  eep_model?: "leisen_reimer" | "bjerksund_stensland_2002" | "barone_adesi_whaley" | null
  dividends?: { ex_date: string; amount: number }[]
  atm_iv: Num
  gex: Num
  vex: Num
  dex?: Num
  cex?: Num
  vomex?: Num
  strikes: number
  style?: "european" | "american" | null
  coverage?: Coverage | null
}

/** The server still accepts and older servers echo "open_interest", the deprecated spelling of the default. */
export type ExposureConvention = "long_calls_short_puts" | "short_all" | "customer_flow"
export type ExposureSlice = "all" | "0dte" | "ex_0dte"
export interface ExposureLevels {
  flip: Num
  positive_wall: Num
  negative_wall: Num
}
export interface ExposureMetricLevels {
  gex: ExposureLevels
  vex: ExposureLevels
  dex: ExposureLevels
  cex: ExposureLevels
  vomex: ExposureLevels
}
export interface ExposureSummary {
  gex: Num
  vex: Num
  dex?: Num
  cex?: Num
  vomex?: Num
  gamma_flip: Num
  call_wall: Num
  put_wall: Num
  oi_coverage?: Num
  available?: boolean
  unavailable_reason?: string | null
  levels?: ExposureMetricLevels
}

export interface Summary {
  symbol: string
  spot: Num
  spot_source?: SpotSource
  as_of: string | null
  version: number
  compute_ms: Num
  exposure: ExposureSummary
  expiries: Expiry[]
  american_approximation?: boolean | null
  coverage?: Coverage | null
}

export type QuoteIssue = "no_quote" | "no_bid" | "no_ask" | "crossed" | "zero_size"
export interface OptionQuote {
  // Absent on servers predating paper trading.
  symbol?: string
  bid_size?: Num
  ask_size?: Num
  tradable?: boolean
  untradable_reason?: string | null
  /** Whether paper orders can fill on this displayed quote; absent on older servers. */
  executable?: boolean
  /** Why they cannot, when executable is false. */
  quote_issue?: QuoteIssue | null
  eep?: Num
  bid: Num
  ask: Num
  mid: Num
  iv: Num
  bid_iv: Num
  ask_iv: Num
  delta: Num
  gamma: Num
  vega: Num
  theta: Num
  vanna: Num
  oi: Num
  /** Cumulative traded contracts for this trading date; null if unknown, absent on older servers. */
  volume?: Num
  vendor_iv: Num
}

export interface ChainRow {
  strike: number
  iv: Num
  gex: Num
  vex: Num
  dex?: Num
  cex?: Num
  vomex?: Num
  call: OptionQuote | null
  put: OptionQuote | null
}

export interface Chain {
  symbol: string
  spot: Num
  spot_source?: SpotSource
  as_of: string | null
  version: number
  expiry: Expiry
  strikes: ChainRow[]
}

export interface ExposureExpiry {
  id: string
  expiry: string
  days: Num
  gex: Num[]
  vex: Num[]
  dex?: Num[]
  cex?: Num[]
  vomex?: Num[]
}
export interface ExposureMatrix {
  symbol: string
  spot: Num
  spot_source?: SpotSource
  as_of: string | null
  version: number
  strikes: number[]
  expiries: ExposureExpiry[]
  convention?: ExposureConvention
  slice?: ExposureSlice
  total_gex: Num[]
  total_vex?: Num[]
  total_dex?: Num[]
  total_cex?: Num[]
  total_vomex?: Num[]
  exposure: ExposureSummary
}

export interface SviFit {
  a: number
  b: number
  rho: number
  m: number
  sigma: number
  rmse_vol_points: number
  points: number
  status: "ok"
  reason: string | null
  fit_ms: number
  butterfly_min_g: Num
  butterfly_k: Num
  butterfly_ok: boolean
}

export interface SsviFit {
  rho: Num
  eta: Num
  gamma: Num
  rmse_vol_points: Num
  status: "ok" | "too_few_points" | "failed"
  reason: string | null
  monotone_adjusted: boolean
  fit_ms: number
}

/** Hagan lognormal SABR for one expiry; alpha is in forward units^(1 - beta). */
export interface SabrFit {
  alpha: number
  beta: number
  rho: number
  nu: number
  beta_calibrated: boolean
  rmse_vol_points: number
  points: number
  status: "ok"
  reason: string | null
  fit_ms: number
  butterfly_min_g: Num
  butterfly_k: Num
  butterfly_ok: boolean
  min_k: Num
  max_k: Num
}

export interface SurfaceExpiry {
  id: string
  expiry: string
  days: Num
  forward: Num
  atm_iv: Num
  points: SmilePoint[]
  ssvi_theta?: Num
  ssvi_rmse_vol_points?: Num
  ssvi_reason?: string | null
  ssvi_min_k?: Num
  ssvi_max_k?: Num
  svi?: SviFit | null
  svi_status?: "ok" | "too_few_points" | "failed"
  svi_reason?: string | null
  svi_points?: number
  svi_fit_ms?: number
  svi_years?: Num
  svi_min_k?: Num
  svi_max_k?: Num
  /** Present only when the request asked for SABR (sabr_beta). */
  sabr?: SabrFit | null
  sabr_status?: "ok" | "too_few_points" | "failed"
  sabr_reason?: string | null
  sabr_fit_ms?: number
}

export interface SmilePoint {
  strike: number
  k: Num
  iv: Num
  bid_iv: Num
  ask_iv: Num
  svi_iv?: Num
  ssvi_iv?: Num
  sabr_iv?: Num
}

export interface Surface {
  symbol: string
  spot: Num
  spot_source?: SpotSource
  as_of: string | null
  version: number
  expiries: SurfaceExpiry[]
  ssvi?: SsviFit
  calendar_violations?: { earlier: string; later: string; k: number; vol_points?: number; tolerance_vol_points?: number }[]
  sabr_beta?: number | "fit"
  sabr_calendar_violations?: { earlier: string; later: string; k: number; vol_points?: number; tolerance_vol_points?: number }[]
}
export interface SurfaceSnapshot {
  as_of: string
  date: string
  slot: string
  spot: Num
  model: "svi"
  expiries: (SurfaceExpiry & { calendar_ok: boolean })[]
}
export interface SurfaceHistory {
  symbol: string
  enabled: boolean
  snapshots: SurfaceSnapshot[]
  /** Most range snapshots returned; the newest are kept. */
  limit: number
  /** Older snapshots in the range were left out. */
  truncated: boolean
  comparisons: { label: "prior_close" | "week" | "month"; date: string; snapshot: SurfaceSnapshot | null }[]
}

/** The replay running beside the live feed: its recording, speed and clock. */
export interface ReplayState {
  objectives?: DrillObjective[]
  challenge?: ScenarioPack
  events?: { type: string; time: string; end?: string; symbols?: string[] }[]
  imported?: boolean
  id?: string
  scenario?: string | null
  seed?: string | null
  generator?: number | null
  date?: string
  start_at?: string
  plan?: string
  durable?: boolean
  /** Preparing the start state: playing unpaced up to start_at. */
  fast_forwarding?: boolean
  /** A lockstep step (PUT until) is playing; writes wait for it. Absent from older servers. */
  stepping?: boolean
  skip_pending?: boolean
  pause_at?: string | null
  restarted_from?: { id: string; at: string }
  settled_through?: string | null
  progress?: number
  file: string
  /** The demo market: a simulated day rather than a recording of real quotes. */
  demo?: boolean
  provider: string
  symbols: string[]
  started: string | null
  delay_seconds: number
  speed: number
  paused: boolean
  finished: boolean
  /** The replay's clock: when the latest event it played was first received. */
  time: string | null
  /** A scenario run's sessions in order; empty for a recording. Absent from older servers. */
  sessions?: ReplaySession[]
  /** A scenario run's last snapshot; null for a recording. Absent from older servers. */
  end?: string | null
}
/** One session of a scenario run: its kind, trading date, and first and last snapshot. */
export interface ReplaySession { session: "regular" | "curb" | "overnight"; date: string; open: string; end: string }
export interface ReplayRecording {
  /** Trading date at the recording start, including the preceding evening's GTH. */
  date?: string | null
  imported?: boolean
  simulated?: boolean
  file: string
  bytes: number
  provider?: string
  symbols?: string[]
  started?: string | null
  delay_seconds?: number
  error?: string
}
/** A simulated day the demo market plays, in these symbols. */
export interface ReplayDemo { objectives?: DrillObjective[]; events?: import("../lib/journal").ScenarioMark[]; goal?: string; session?: "regular" | "overnight"; date?: string; seed?: string; generator?: number; id?: string; title?: string; description?: string; provider: string; symbols: string[]; started: string; sessions?: ReplaySession[]; end?: string }
export interface RunInput {
  challenge?: ScenarioPack
  scenario_source?: string
  kind: "scenario" | "recording"
  version: number
  sha256: string
  date: string
  started: number
  id?: string
  name?: string
  size?: number
  builtin?: boolean
  generator?: number
  /** Scenario output revision: 9 gives every strike of an ETF monthly its monthly open interest, and 8 froze ETF prices at the stock close; older runs keep their saved revision. */
  revision?: number
  seed?: string
}
export interface VerificationRun {
  drill?: DrillGrade
  id: string
  file: string
  inputs: RunInput[]
  plan: string
  recorded_journal?: RunJournal
}
export interface VerificationCost {
  estimated_seconds: number
  warning: string | null
}
export interface RunVerification {
  cost?: VerificationCost
  status: "idle" | "running" | "passed" | "failed"
  message: string
  progress?: number
  transactions?: number
  equity?: string | null
  head?: string | null
  build?: string
  time?: string | null
  finished_at?: string
  run?: VerificationRun
}
export interface RunJournal {
  transactions: number
  head: string
  bytes: number
}
export interface ReplayHistory extends ReplayState {
  drill?: DrillGrade
  personal_best?: number
  /** False until a passed verification of the best run recomputes its score. */
  personal_best_verified?: boolean
  completed_at?: string
  journal_size?: import("./trading-types").JournalSize
  verification_cost?: VerificationCost
  verification?: RunVerification
  journal?: RunJournal
  journal_found?: RunJournal
  torn?: boolean
  bytes_cut?: number
  truncated?: boolean
  mismatch?: boolean
  integrity_message?: string
  id: string
  /** The plan's display name; plan is its id. Absent from older servers. */
  plan_id?: string | null
  plan_name?: string
  result: "pass" | "fail" | "open"
  pnl: string | null
  valuation_complete?: boolean
  error?: string
  /** A crash interrupted the run: POST /api/replay {resume} continues it. Absent from older servers. */
  interrupted?: boolean
  read_only: true
}
export interface ReplayListing {
  write?: "open" | "token" | "disabled"
  history?: ReplayHistory[]
  /** Where the server keeps recordings; absent for callers it does not tell its paths. */
  directory?: string
  recordings: ReplayRecording[]
  /** The default demo day, and every one; absent from older servers. */
  demo?: ReplayDemo | null
  demos?: ReplayDemo[]
  replay: ReplayState | null
}

export interface Tick {
  trading?: TradingStatus | null
  accounts?: AccountBrief[] | null
  /** Replay ticks carry the replay's state. */
  replay?: ReplayState
  type: "tick" | "replay_tick"
  feed: { state: FeedState; message: string }
  underlyings: UnderlyingSnapshot[]
  engine: EngineMetrics
  market?: MarketSession | null
  circuit_breaker?: CircuitBreaker | null
}

export type CandleInterval = "1m" | "5m" | "15m" | "30m" | "1h" | "1d"
/** One OHLC bar; t is its start in Unix seconds of market-data time. */
export interface Candle { t: number; o: number; h: number; l: number; c: number }
export interface Candles { symbol: string; interval: CandleInterval; bars: Candle[] }

/** A price band, such as one or two standard deviations of a probability cone. */
export interface PriceRange { low: number; high: number }
/** Odds of finishing above or below a price by a horizon, or touching it on the way. */
export interface PriceOdds { price: number; above: number | null; below: number | null; touch: number | null }
export interface ProbabilityHorizon {
  days: number
  /** When the horizon ends: today's regular close for 0 days. */
  until: string
  /** Standard deviation of the log price to `until`, from the implied term structure. */
  sigma: number | null
  one_sd: PriceRange | null
  two_sd: PriceRange | null
  prices: PriceOdds[]
}
export interface Probability { symbol: string; as_of: string; spot: number | null; horizons: ProbabilityHorizon[]; model: string }

/** Current snapshot metrics. Every vol, RR/BF and slope is in vol points. */
export interface ConstantVol {
  days: number
  variance: number | null
  vol: number | null
  near: string | null
  next: string | null
  truncated: boolean
  proxy: boolean
  reason: string | null
}
export interface DeltaSkew {
  call: { strike: number | null; vol: number | null; reason: string | null }
  put: { strike: number | null; vol: number | null; reason: string | null }
  rr: number | null
  bf: number | null
}
export interface RealizedEstimate {
  vol: number | null
  fallback: boolean
  reason: string | null
}
export interface VolCone {
  sessions: number
  days_used: number
  observations: number
  min: number | null
  p10: number | null
  p25: number | null
  p50: number | null
  p75: number | null
  p90: number | null
  max: number | null
  current: number | null
  current_percentile: number | null
  implied_days: number
  implied_vol: number | null
  implied_proxy: boolean
  implied_reason: string | null
}
export interface HistoryRank {
  current: Num
  rank: Num
  percentile: Num
  z_score: Num
  sessions: number
  window: number
}
export interface VolatilityScannerRow {
  symbol: string
  as_of: string | null
  realized_as_of: string | null
  version: number
  feed_state: string
  iv30: Num
  iv_basis: string
  iv_rank: Num
  iv_percentile: Num
  history_sessions: number
  proxy_sessions: number
  proxy_name: string | null
  vrp: Num
  rr25: Num
  rr25_rank: Num
  rr25_sessions: number
  term_ratio: Num
  today_percent: Num
  today_points: Num
  truncated: boolean
  proxy: boolean
  reason: string | null
}
export interface VolatilityScanner {
  rows: VolatilityScannerRow[]
  simulated: boolean
  provider: string
  units: "vol_points"
}
export interface Volatility {
  iv_rank?: Num
  iv_percentile?: Num
  iv_z_score?: Num
  history_ranks?: Record<string, HistoryRank>
  history_sessions?: number
  history_basis?: { current: "own_mfiv" | "own_atm" | "missing"; own_sessions: number; proxy_sessions: number; window: number }
  proxy?: { name: string | null; used: boolean; start: string | null }
  history_values?: { date: string; value: number; source: string }[]
  ex_post_vrp?: ExPostVrp | null
  event_volatility?: EventVolatility[]
  symbol: string
  as_of: string
  version: number
  spot: number | null
  forward: number | null
  units: "vol_points"
  mfiv: {
    expiries: { id: string; minutes: number; variance: number | null; vol: number | null;
      k0: number | null; low: number | null; high: number | null; strikes: number;
      lower_stop: "window" | "zero_bids"; upper_stop: "window" | "zero_bids";
      truncated: boolean; proxy: boolean; eep: string; reason: string | null }[]
    constant: ConstantVol[]
  }
  atm: {
    expiries: { id: string; minutes: number; vol: number | null; source: string;
      slope: number | null; curvature: number | null; reason: string | null }[]
    constant: ConstantVol[]
  }
  skew: {
    delta_convention: string
    expiries: { id: string; source: string; delta25: DeltaSkew; delta10: DeltaSkew;
      slope: number | null; curvature: number | null }[]
    days: number
    delta25: DeltaSkew
    delta10: DeltaSkew
    proxy: boolean
    reason: string | null
  }
  term: { mfiv9_30: number | null; mfiv30_93: number | null; atm30_7: number | null; truncated: boolean; proxy: boolean }
  realized: {
    daily_as_of: string | null
    windows: { sessions: number; close_to_close: RealizedEstimate; parkinson: RealizedEstimate;
      garman_klass: RealizedEstimate; yang_zhang: RealizedEstimate }[]
    cones: VolCone[]
    intraday: { date: string; vol: number | null; returns: number; observed_minutes: number;
      session_minutes: number; partial: boolean; reason: string | null }[]
    today: number | null
  }
  vrp: { spread: number | null; ratio: number | null; truncated: boolean; proxy: boolean; reason: string | null }
  implied_moves: {
    intervals: { from: string; to: string; forward_variance: number | null; sessions: number;
      calendar_arbitrage: boolean; proxy: boolean; truncated: boolean; reason: string | null }[]
    sessions: { date: string; points: number | null; percent: number | null; forward: number | null;
      shared: boolean; calendar_arbitrage: boolean; proxy: boolean; truncated: boolean;
      label: string | null; reason: string | null }[]
    today_points: number | null
    today_percent: number | null
    today_reason: string | null
    today_proxy: boolean
    today_truncated: boolean
    today_calendar_arbitrage: boolean
  }
  sources: Record<"mfiv" | "atm" | "skew" | "term" | "realized" | "vrp" | "implied_moves", string>
}
export interface EventVolatility {
  date: string
  session: string
  label: string
  timing: string
  time: string | null
  near: string | null
  next: string | null
  baseline_variance: Num
  variance_premium: Num
  percent: Num
  points: Num
  forward: Num
  proxy: boolean
  truncated: boolean
  calendar_arbitrage: boolean
  reason: string | null
}

export interface VolatilitySeriesRow {
  t: number
  sample_time?: number
  mfiv30?: Num
  atm30?: Num
  rr25?: Num
  bf25?: Num
  ratio9_30?: Num
  ratio30_93?: Num
  vix?: Num
  vix_minus_mfiv?: Num
  vix_sample_time?: number
  rv21?: Num
  proxy_iv30?: Num
  sources: Record<string, string | null>
}
export interface VolatilitySeries {
  symbol: string
  interval: "1m" | "1d"
  fields: string[]
  rows: VolatilitySeriesRow[]
}
export interface ExPostVrp {
  proxy: boolean
  implied_source: string
  realized_source: string
  convention: string
  points: { date: string; end: string; implied: Num; realized: Num; variance: Num; vol_points: Num; source: string }[]
  summaries: { years: number; observations: number; proxy_observations: number; from: string; to: string;
    mean_variance: Num; median_variance: Num; mean_vol_points: Num; median_vol_points: Num; positive_share: Num }[]
}

export interface DrillObjective { id: string; type: "max_net_vega" | "min_floor_room" | "flat_by" | "max_loss"; limit: number; at?: string }
export interface DrillGrade { score: number | null; passed: number; total: number; complete_run: boolean; basis: string; objectives: { id: string; type: string; passed: boolean | null; observed: number | null }[] }
export interface ScenarioPack { version: 1; scenario: { id: string; title: string; [key: string]: unknown }; seed: string; plan: string; challenge?: { id: string; title: string } }
/** One option print on the tape; see FlowTape. Simulated prints come only from the demo market. */
export interface FlowPrint {
  sequence: number
  time: string
  symbol: string
  expiry: string
  strike: number
  type: "call" | "put"
  price: number
  size: number
  premium: number
  bid: number | null
  ask: number | null
  quote_time: string | null
  side: "bid" | "ask" | "mid" | "outside" | "unquoted"
  aggressor: "buy" | "sell" | null
  venue: number | null
  sweep: boolean
  block: boolean
  group: number | null
  simulated: boolean
}
export interface FlowTotals {
  call_net: number
  put_net: number
  net: number
  bought: number
  sold: number
  unclassified: number
  contracts: number
  prints: number
}
export interface FlowExpiry {
  expiry: string
  call_net: number
  put_net: number
  net: number
  bought: number
  sold: number
  unclassified: number
  contracts: number
  prints: number
}
export interface FlowStrike {
  expiry: string
  strike: number
  call_net: number
  put_net: number
  net: number
  bought: number
  sold: number
  unclassified: number
  contracts: number
  prints: number
}
/** GET /api/underlyings/{symbol}/flow. source "none" means the feed has no trades; message says so. */
export interface Flow {
  symbol: string
  provider: string
  trades: boolean
  source: "feed" | "simulated" | "none"
  message: string | null
  as_of: string | null
  block_size: number
  capacity: number
  retained: number
  total: number
  evicted: number
  /** Feed-wide: trades the event queue dropped under overload, never on the tape. */
  dropped_trades: number
  matched: number
  totals: FlowTotals
  expiries: FlowExpiry[]
  strikes: FlowStrike[]
  prints: FlowPrint[]
  model: string
}
export interface FlowQuery {
  type?: "call" | "put"
  side?: FlowPrint["side"][]
  only?: "sweep" | "block" | "multi_leg"
  min_premium?: number
  limit?: number
}

/** Moves are fractions of spot; realized is signed. */
export interface EarningsMove {
  symbol: string
  date: string
  session: "before_open" | "after_close"
  label: string | null
  source: "recorded" | "imported"
  implied: number | null
  implied_at: string | null
  expiry: string | null
  strike: number | null
  straddle: number | null
  spot: number | null
  realized: number | null
  before: string | null
  after: string | null
  close_before: number | null
  close_after: number | null
  priced: "over" | "under" | null
}
export interface EarningsSummary {
  events: number
  over: number
  under: number
  imported: number
  over_rate: number | null
  mean_implied: number | null
  mean_realized: number | null
}
export interface EarningsHistory {
  symbol: string | null
  moves: EarningsMove[]
  summary: EarningsSummary
  error: string | null
  model: string
}
export interface EarningsImport {
  added: number
  skipped: string[]
}

/** Imported outside portfolios: analysis only, never paper accounts, never traded. */
export interface AnalysisPortfolioSummary {
  id: string
  name: string
  format: string
  imported: string
  holdings: number
  analysis_only: true
  read_only: true
}
export interface AnalysisPortfolios {
  portfolios: AnalysisPortfolioSummary[]
  formats: string[]
  note: string
  error: string | null
}
export type AnalysisFormat = "auto" | "generic" | "tastytrade" | "schwab" | "ibkr"
export interface AnalysisHolding {
  symbol: string
  quantity: number
  source: string
  cost: number | null
  underlying: string
  type: "call" | "put" | "shares"
  expiry: string | null
  strike: number | null
  multiplier: number
  mark: number | null
  value: number | null
  unrealised: number | null
  delta: number | null
  gamma: number | null
  vega: number | null
  theta: number | null
  status: "priced" | "unpriced" | "no_market_data" | "not_in_chain" | "expired"
}
export interface AnalysisExposureRow {
  underlying: string
  dollar_delta: number | null
  dollar_gamma_1pct: number | null
  vega: number | null
  theta: number | null
}
export interface AnalysisExposure {
  aggregate: Omit<AnalysisExposureRow, "underlying">
  underlyings: AnalysisExposureRow[]
  complete: boolean
}
export interface AnalysisPortfolio {
  portfolio: string
  name: string
  analysis_only: true
  read_only: true
  note: string
  as_of: string | null
  unpriced: string[]
  complete: boolean
  id: string
  format: string
  imported: string
  holdings: AnalysisHolding[]
  skipped: string[]
  value: number | null
  cost: number | null
  unrealised: number | null
  exposure: AnalysisExposure
  views: string[]
}
export interface AnalysisBeta {
  underlying: string
  beta: number | null
  source: string | null
  observations: number
}
export interface AnalysisProfile {
  portfolio: string
  name: string
  analysis_only: true
  read_only: true
  note: string
  as_of: string | null
  unpriced: string[]
  complete: boolean
  view: "profile"
  underlying: string | null
  benchmark: string | null
  reference: string
  spot: Num
  vol_points: number
  percent: number[]
  prices: Num[]
  curves: { days: number; time: string; pnl: Num[]; clamped: boolean }[]
  betas: AnalysisBeta[]
  model: string
}
export interface AnalysisGrid {
  portfolio: string
  name: string
  analysis_only: true
  read_only: true
  note: string
  as_of: string | null
  unpriced: string[]
  complete: boolean
  view: "grid"
  spot_percent: number[]
  vol_points: number[]
  pnl: Num[][]
  clamped: boolean[][]
  model: string
}
/** GET /api/analysis/portfolios/{id}/risk/stress: no floor or paper margin, since this is not an account. */
export interface AnalysisStressScenario {
  id: string
  name: string
  from: string
  to: string
  label: string
  source_note: string
  sources: string[]
  complete: boolean
  missing_underlyings: string[]
  pnl: number | null
  clamped: boolean
}
export interface AnalysisStress {
  portfolio: string
  name: string
  analysis_only: true
  read_only: true
  note: string
  as_of: string | null
  unpriced: string[]
  complete: boolean
  view: "stress"
  stress: AnalysisStressScenario[]
  model: string
}
/** GET /api/analysis/portfolios/{id}/risk/var: one-day historical VaR and ES. */
export interface AnalysisVar {
  portfolio: string
  name: string
  analysis_only: true
  read_only: true
  note: string
  as_of: string | null
  unpriced: string[]
  complete: boolean
  view: "var"
  sticky_strike: TailRisk
  atm_vol_change: TailRisk
  model: string
}

export type SearchStructure = "vertical" | "condor" | "butterfly" | "calendar" | "single" | "covered"
export type SearchRank = "expected" | "risk_neutral" | "pop" | "return_on_risk"
/** GET /api/underlyings/{symbol}/optimizer's query; omitted fields take the server's defaults. */
export interface StrategySearchQuery {
  target: number
  budget: number
  date?: string
  expiries?: string[]
  structures?: SearchStructure[]
  rank?: SearchRank
  vol_points?: number
  price?: "natural" | "mid"
  limit?: number
  max_candidates?: number
}
export interface StrategySearchLeg {
  symbol: string
  side: "buy" | "sell"
  ratio: number
  type: "call" | "put"
  strike: number
  expiry: string
  bid: number | null
  ask: number | null
  mid: number | null
  iv: number
}
/** Per unit: net is the entry price (debit positive); losses, profits and expectations are dollars. */
export interface StrategyCandidate {
  name: string
  structure: SearchStructure
  legs: StrategySearchLeg[]
  shares: number
  net: number
  max_loss: number
  max_profit: number | null
  breakevens: number[]
  pop: { risk_neutral: number; user: number }
  expected: { risk_neutral: number; user: number }
  return_on_risk: number
  quantity: number
  valued_at: string
  sigma: { risk_neutral: number; user: number }
}
export interface StrategySearch {
  symbol: string
  as_of: string
  spot: number
  target_price: number
  target_date: string
  target_time: string
  budget: number
  vol_points: number
  rank: SearchRank
  price: "natural" | "mid"
  structures: SearchStructure[]
  expiries: string[]
  skipped: { expiry: string; reason: string }[]
  considered: number
  evaluated: number
  unbounded: number
  over_budget: number
  within_budget: number
  truncated: boolean
  max_candidates: number
  /** No at-the-money term structure: the distributions used an expiry's ATM IV over the time instead. */
  variance_fallback: boolean
  candidates: StrategyCandidate[]
  label: string
  model: string
}
