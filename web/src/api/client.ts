import type { ScenarioPack } from "./types"
import { announceDestination, checkWriteDestination } from "./destination"
import type { BacktestComparison, BacktestListing, BacktestState, BacktestStart } from "./backtest-types"
import type { Playbook, PlaybooksResponse, PassOdds } from "./playbook-types"
import type { StrategyTemplate, TemplateResult } from "../lib/strategy"
import type { Volatility, VolatilitySeries } from "./types"
import type { AnalysisFormat, AnalysisGrid, AnalysisPortfolio, AnalysisPortfolios, AnalysisProfile, AnalysisStress, AnalysisVar, EarningsHistory, EarningsImport, Flow, FlowQuery } from "./types"
import type { NotificationChannel, NotificationHistory, NotificationStatus, TokenReloadResponse, UnderlyingSubscription } from "./types"
import type { CandleInterval, Candles, Chain, ExposureConvention, ExposureSlice, ExposureMatrix, Probability, ReplayListing, ReplayState, Status, StrategySearch, StrategySearchQuery, Summary, Surface, RunVerification } from "./types"
import type { RulePack, RulePackValidation, RulesCompareRequest, RulesCompareResponse, Account, AccountsResponse, UpdateAccountRequest, UpdateAccountResponse, DeleteAccountResponse, AlertDeleted, AlertRequest, AlertResponse, AlertsResponse, CancelAllResponse, CancelRequest, ClosePositionsResponse, CreateAccountRequest, CreateAccountResponse, DayNote, EquityHistory, FillsResponse, FlattenPreview, FlattenPricing, GroupResponse, Guardrails, HedgeSuggestions, HedgeTarget, KillResponse, Limits, Money, NewOrder, OrderChange, OrderPreview, OrderResponse, OrdersResponse, PlansResponse, Portfolio, ResetRequest, Risk, RiskProfile, RiskProfileQuery, SettlementsResponse, SettlementResponse, Side, StockPreview, SubmitOrderResponse, TradeNote, TradeNoteResponse, TradesResponse, WhatIfResponse, WriteMode, StockOrderRequest, StockOrderResponse, StockOrdersResponse, AccountGroupDeleted, AccountGroupInput, AccountGroup, AccountGroupsResponse, CopyOrderResponse } from "./trading-types"
import { activeAccount, MAIN_ACCOUNT } from "../lib/active-account"
import { dataSource } from "../lib/data-source"
import { isSandboxToken, writeToken } from "../lib/write-token"

/** What a replay plays: a recording in the recordings directory, or the demo market. */
export type ReplaySource = { file: string } | { demo: true | string }
export interface ReplayControl { speed?: number; paused?: boolean; skip?: boolean; until?: string; abort?: boolean; play_until?: string }
export interface ReplayResult { replay: ReplayState | null; settled_through?: string; aborted?: boolean; message?: string }
export interface ReplayStart { copy_settings_from?: string; plan?: string; start_at?: string; paused?: boolean; seed?: string; date?: string }

export class ApiError extends Error {
  constructor(
    readonly status: number,
    message: string,
    readonly code: string = "HTTP_ERROR",
    readonly actual: number | string | null = null,
    readonly limit: number | string | null = null,
    readonly scope: string | null = null,
  ) {
    super(message)
    this.name = "ApiError"
  }
}

/** openportd refused the request for want of its token (--require-token), not because it is down. */
export function tokenRefused(error: unknown): boolean {
  return error instanceof ApiError && (error.status === 401 || error.code === "WRITE_TOKEN_REQUIRED")
}

export function mapApiError(status: number, body: unknown, fallback: string): ApiError {
  const error = body && typeof body === "object" && "error" in body ? body.error : null
  if (typeof error === "string") return new ApiError(status, error)
  if (error && typeof error === "object") {
    const e = error as Record<string, unknown>
    return new ApiError(status, typeof e.message === "string" ? e.message : fallback,
      typeof e.code === "string" ? e.code : "HTTP_ERROR",
      typeof e.actual === "string" || (typeof e.actual === "number" && Number.isFinite(e.actual)) ? e.actual : null,
      typeof e.limit === "string" || (typeof e.limit === "number" && Number.isFinite(e.limit)) ? e.limit : null,
      typeof e.scope === "string" ? e.scope : null)
  }
  return new ApiError(status, fallback)
}

/**
 * A write token's Authorization header. Header values travel as Latin-1 bytes, and fetch
 * throws on any character above U+00FF: the token goes as its UTF-8 bytes, which is what
 * openportd compares (and what the WebSocket subprotocol carries, in hex).
 */
export function bearer(token: string): string {
  return `Bearer ${Array.from(new TextEncoder().encode(token), (byte) => String.fromCharCode(byte)).join("")}`
}

async function request<T>(path: string, init: RequestInit): Promise<T> {
  const response = await fetch(path, init)
  if (!response.ok) {
    const body: unknown = await response.json().catch(() => null)
    const error = mapApiError(response.status, body, `${response.status} ${response.statusText}`)
    const sent = new Headers(init.headers).get("Authorization")
    const token = writeToken.get()
    if (isSandboxToken(token) && sent === bearer(token) && response.status === 403 &&
        (error.code === "SANDBOX_EXPIRED" || error.code === "WRITE_TOKEN_REQUIRED")) {
      activeAccount.set(MAIN_ACCOUNT, "automatic")
      dataSource.set("live", "automatic")
      writeToken.set("")
      announceDestination("The sandbox expired or its write access ended.")
    }
    throw error
  }
  return (await response.json()) as T
}

/** On the replay every route is the replay's: /api/X becomes /api/replay/X. Replay controls stay put. */
function routed(path: string): string {
  if (path === "/api/tokens/reload") return path
  if (path === "/api/backtests" || path.startsWith("/api/backtests/")) return path
  // Earnings history and analysis portfolios belong to the daemon, whatever is playing.
  if (path.startsWith("/api/earnings") || path.startsWith("/api/analysis/")) return path
  if (path === "/api/replay" || path.startsWith("/api/replay/")) return path
  const source = dataSource.get()
  if (source.startsWith("history:")) return path.replace(/^\/api\//, `/api/replay/history/${encodeURIComponent(source.slice(8))}/`)
  return source === "replay" ? path.replace(/^\/api\//, "/api/replay/") : path
}
export function readHeaders(): Record<string, string> {
  const token = writeToken.get()
  return { Accept: "application/json", ...(token ? { Authorization: bearer(token) } : {}) }
}
const get = <T,>(path: string, signal?: AbortSignal) => request<T>(routed(path), { signal, headers: readHeaders() })
/** A POST that computes from its body and changes nothing, so read access suffices. */
const compute = <T,>(path: string, body: unknown, signal?: AbortSignal) => request<T>(path, {
  method: "POST", signal, headers: { ...readHeaders(), "Content-Type": "application/json" }, body: JSON.stringify(body),
})

export async function downloadFile(path: string, filename: string) {
  const response = await fetch(path, { headers: readHeaders() })
  if (!response.ok) throw mapApiError(response.status, await response.json().catch(() => null), response.statusText)
  const url = URL.createObjectURL(await response.blob())
  const link = document.createElement("a")
  link.href = url
  link.download = filename
  link.click()
  setTimeout(() => URL.revokeObjectURL(url), 1000)
}
export const downloadCsv = downloadFile

function write<T>(path: string, method: "POST" | "PUT" | "PATCH" | "DELETE", mode: WriteMode, body?: unknown, rawJson = false) {
  const headers: Record<string, string> = { Accept: "application/json", "Content-Type": "application/json" }
  if (mode === "disabled") return Promise.reject(new ApiError(403, "Trading writes are disabled by the server.", "WRITE_DISABLED"))
  if (mode === "token") {
    const token = writeToken.get()
    if (!token) return Promise.reject(new ApiError(403, "Enter a write token to continue.", "WRITE_TOKEN_REQUIRED"))
    headers.Authorization = bearer(token)
  }
  return request<T>(path, { method, headers, ...(body === undefined ? {} : { body: rawJson ? String(body) : JSON.stringify(body) }) })
}

/** Account mutations require the destination captured by the action's caller.
 * Server operations and requests naming their target use write directly instead.
 */
function accountWrite<T>(path: string, method: "POST" | "PUT" | "PATCH" | "DELETE", mode: WriteMode, body?: unknown) {
  try { checkWriteDestination() } catch (error) { return Promise.reject(error) }
  return write<T>(routed(path), method, mode, body)
}
/** Account dry runs do not mutate state and never request destination confirmation. */
function previewWrite<T>(path: string, method: "POST", mode: WriteMode, body?: unknown) {
  return write<T>(routed(path), method, mode, body)
}

const underlying = (symbol: string) => `/api/underlyings/${encodeURIComponent(symbol)}`
/** GET /api/risk/profile's query; defaults are left to the server. */
export function riskProfilePath(query: RiskProfileQuery): string {
  const params = new URLSearchParams()
  if (query.underlying) params.set("underlying", query.underlying)
  else if (query.benchmark) params.set("benchmark", query.benchmark)
  if (query.days?.length) params.set("days", query.days.join(","))
  if (query.term_scaled) params.set("term_scaled", "true")
  if (query.iv) params.set("iv", String(query.iv))
  if (query.range != null) params.set("range", String(query.range))
  if (query.steps != null) params.set("steps", String(query.steps))
  const betas = Object.entries(query.betas ?? {}).map(([symbol, beta]) => `${symbol}:${beta}`)
  if (betas.length) params.set("betas", betas.join(","))
  if (query.dynamics && query.dynamics !== "sticky_strike") params.set("dynamics", query.dynamics)
  const legs = Object.entries(query.legs ?? {}).filter(([, quantity]) => quantity !== 0).map(([symbol, quantity]) => `${symbol}:${quantity}`)
  if (legs.length) params.set("legs", legs.join(","))
  if (query.held === false) params.set("held", "false")
  // The server reads "+" as a plus sign, so the padded OSI symbols' spaces go as %20.
  return `/api/risk/profile${params.size ? `?${params.toString().replace(/\+/g, "%20")}` : ""}`
}
/** GET /api/underlyings/{symbol}/optimizer's query. */
export function optimizerPath(symbol: string, query: StrategySearchQuery): string {
  const params = new URLSearchParams({ target: String(query.target), budget: String(query.budget) })
  if (query.date) params.set("date", query.date)
  if (query.expiries?.length) params.set("expiry_ids", query.expiries.join(","))
  if (query.structures?.length) params.set("structures", query.structures.join(","))
  if (query.rank) params.set("rank", query.rank)
  if (query.vol_points) params.set("vol_points", String(query.vol_points))
  if (query.price) params.set("price", query.price)
  if (query.limit != null) params.set("limit", String(query.limit))
  if (query.max_candidates != null) params.set("max_candidates", String(query.max_candidates))
  return `${underlying(symbol)}/optimizer?${params}`
}
/** GET /api/underlyings/{symbol}/flow's query; defaults are left to the server. */
export function flowPath(symbol: string, query: FlowQuery): string {
  const params = new URLSearchParams()
  if (query.type) params.set("type", query.type)
  if (query.side?.length) params.set("side", query.side.join(","))
  if (query.only) params.set("only", query.only)
  if (query.min_premium) params.set("min_premium", String(query.min_premium))
  if (query.limit) params.set("limit", String(query.limit))
  return `${underlying(symbol)}/flow${params.size ? `?${params}` : ""}`
}
/** Trading routes act on the active account; the main one needs no parameter. */
function scoped(path: string): string {
  const account = activeAccount.get()
  // A replay has one account of its own.
  if (account === MAIN_ACCOUNT || dataSource.get() !== "live") return path
  return `${path}${path.includes("?") ? "&" : "?"}account=${encodeURIComponent(account)}`
}

export const api = {
  createSandbox: () => request<{ account: string; token: string; idle_seconds: number; simulated: true }>("/api/sandboxes", {
    method: "POST", headers: { Accept: "application/json", "Content-Type": "application/json" }, body: "{}",
  }),
  backtests: (signal?: AbortSignal) => get<BacktestListing>("/api/backtests", signal),
  backtest: (id: string, signal?: AbortSignal) => get<BacktestState>(`/api/backtests/${encodeURIComponent(id)}`, signal),
  /** One playbook or 2–8 selectors sharing one account in lexical ID order. */
  startBacktest: (body: BacktestStart, mode: WriteMode) => write<BacktestState>("/api/backtests", "POST", mode, body),
  cancelBacktest: (id: string, mode: WriteMode) => write<BacktestState>(`/api/backtests/${encodeURIComponent(id)}`, "DELETE", mode),
  compareBacktests: (ids: string[], signal?: AbortSignal) => get<BacktestComparison>(`/api/backtests/compare?ids=${ids.map(encodeURIComponent).join(",")}`, signal),
  keepBacktest: (id: string, keep: boolean, mode: WriteMode) => write<BacktestState>(`/api/backtests/${encodeURIComponent(id)}`, "PUT", mode, { keep }),
  deleteBacktest: (id: string, mode: WriteMode) => write<{ id: string; deleted: true }>(`/api/backtests/${encodeURIComponent(id)}?purge=true`, "DELETE", mode),
  backtestPlans: (signal?: AbortSignal) => request<PlansResponse>("/api/plans", { signal, headers: readHeaders() }),
  backtestPlaybooks: (signal?: AbortSignal) => request<PlaybooksResponse>("/api/playbooks", { signal, headers: readHeaders() }),
  testNotification: (channel: string, mode: WriteMode) => write<{ queued: boolean }>("/api/notifications/test", "POST", mode, { channel }),
  configureNotification: (channel: string, settings: Pick<NotificationChannel, "enabled" | "events" | "floor_distance">, mode: WriteMode) =>
    write<NotificationStatus>(`/api/notifications/channels/${encodeURIComponent(channel)}`, "PUT", mode, settings),
  /** The live server's underlyings and whether they can change while it runs; never a replay's. */
  underlyingSubscription: (signal?: AbortSignal) => request<UnderlyingSubscription>("/api/underlyings", { signal, headers: readHeaders() }),
  /** Admin: subscribe to an underlying while the server runs (a polled feed); not kept across a restart. */
  subscribeUnderlying: (symbol: string, mode: WriteMode) => write<UnderlyingSubscription>("/api/underlyings", "POST", mode, { symbol }),
  /** Admin: remove an underlying added while running, once no account holds, works or watches it. */
  unsubscribeUnderlying: (symbol: string, mode: WriteMode) =>
    write<UnderlyingSubscription>(`/api/underlyings/${encodeURIComponent(symbol)}`, "DELETE", mode),
  /** The server's kept notifications of one account; the source is a parameter, so the path is never a replay's. */
  notificationHistory: (account: string, source: "live" | "replay", signal?: AbortSignal) =>
    request<NotificationHistory>(`/api/notifications/history?${new URLSearchParams({ account, source })}`, { signal, headers: readHeaders() }),
  playbooks: (signal?: AbortSignal) => get<PlaybooksResponse>(scoped("/api/playbooks"), signal),
  savePlaybook: (definition: Playbook, mode: WriteMode) => accountWrite<PlaybooksResponse>(scoped(`/api/playbooks${definition.version ? `/${encodeURIComponent(definition.id)}` : ""}`), definition.version ? "PUT" : "POST", mode, definition),
  deletePlaybook: (id: string, version: number, mode: WriteMode) => accountWrite<PlaybooksResponse>(scoped(`/api/playbooks/${encodeURIComponent(id)}?version=${version}`), "DELETE", mode),
  playbookMode: (id: string, value: "off" | "stage" | "auto", mode: WriteMode) => accountWrite<PlaybooksResponse>(scoped(`/api/playbooks/${encodeURIComponent(id)}/mode`), "PUT", mode, { mode: value }),
  stagedAction: (id: string, action: "send" | "dismiss", mode: WriteMode) => accountWrite<PlaybooksResponse>(scoped(`/api/playbooks/staged/${encodeURIComponent(id)}/${action}`), "POST", mode, {}),
  passOdds: (days: number, samples: number, playbook = "", signal?: AbortSignal) => get<PassOdds>(scoped(`/api/account/pass-odds?days=${days}&samples=${samples}${playbook ? `&playbook=${encodeURIComponent(playbook)}` : ""}`), signal),
  /** Pass odds with challenge economics; payout odds and amount replace the simulated first payout. */
  passEconomics: (days: number, samples: number, override: { payout_odds?: number; payout?: Money }, signal?: AbortSignal) => {
    const query = new URLSearchParams({ days: String(days), samples: String(samples), economics: "true" })
    if (override.payout_odds != null) query.set("payout_odds", String(override.payout_odds))
    if (override.payout != null) query.set("payout", override.payout)
    return get<PassOdds>(scoped(`/api/account/pass-odds?${query}`), signal)
  },
  /** Live accounts only: replays need their own recorded attempt. */
  rulesCompare: (body: RulesCompareRequest, signal?: AbortSignal) => compute<RulesCompareResponse>(scoped("/api/account/rules-compare"), body, signal),
  validateRulePack: (pack: RulePack | unknown, signal?: AbortSignal) => compute<RulePackValidation>("/api/rule-packs/validate", pack, signal),
  buildTemplate: (template: StrategyTemplate, near: Chain, signal?: AbortSignal) => {
    const strikes = near.strikes.map((row) => row.strike).filter(Number.isFinite)
    const query = new URLSearchParams({ symbol: near.symbol, expiry: near.expiry.id, template: JSON.stringify(template) })
    if (strikes.length) { query.set("min_strike", String(Math.min(...strikes))); query.set("max_strike", String(Math.max(...strikes))) }
    return get<TemplateResult>(`/api/strategy-template?${query}`, signal)
  },
  previewOrder: (order: NewOrder, mode: WriteMode, floor_share = 0.5) => previewWrite<OrderPreview>(scoped("/api/orders/preview"), "POST", mode, { ...order, floor_share }),
  whatIf: (candidates: readonly { name: string; orders: readonly NewOrder[] }[], mode: WriteMode) =>
    previewWrite<WhatIfResponse>(scoped("/api/orders/what-if"), "POST", mode, { candidates: candidates.map(({ name, orders }) => ({
      name, orders: orders.map((order) => Object.fromEntries(Object.entries(order).filter(([key]) => key !== "client_order_id"))),
    })) }),
  previewChange: (id: string, change: OrderChange, mode: WriteMode, floor_share = 0.5) =>
    previewWrite<OrderPreview>(scoped(`/api/orders/${encodeURIComponent(id)}/preview`), "POST", mode, { ...change, floor_share }),
  equity: async (signal?: AbortSignal): Promise<EquityHistory> => {
    const base = scoped("/api/account/equity")
    const path = `${base}${base.includes("?") ? "&" : "?"}limit=2000`
    let page = await get<EquityHistory>(path, signal)
    const samples = [...page.samples]
    while (page.next) {
      page = await get<EquityHistory>(`${path}&cursor=${encodeURIComponent(page.next)}`, signal)
      samples.push(...page.samples)
    }
    return { ...page, samples }
  },
  updateGuardrails: (expected_revision: string, guardrails: Guardrails, mode: WriteMode) => accountWrite<Risk>(scoped("/api/risk/guardrails"), "PUT", mode, { expected_revision, guardrails }),
  portfolio: (signal?: AbortSignal) => get<Portfolio>(scoped("/api/portfolio"), signal),
  orders: (status: "open" | "all" = "all", signal?: AbortSignal) => get<OrdersResponse>(scoped(`/api/orders?status=${status}`), signal),
  settlements: (signal?: AbortSignal) => get<SettlementsResponse>(scoped("/api/settlements"), signal),
  fills: (signal?: AbortSignal) => get<FillsResponse>(scoped("/api/fills"), signal),
  fillQuality: (attempt: "current" | "all", signal?: AbortSignal) =>
    get<import("./trading-types").FillQuality>(scoped(`/api/fills/quality?attempt=${attempt}`), signal),
  /** Read-only analysis of a broker export: never routed to a replay, nothing stored. */
  calibrateFills: (csv: string, format: import("./trading-types").CalibrationFormat, signal?: AbortSignal) =>
    request<import("./trading-types").Calibration>("/api/fills/calibration", { method: "POST", signal,
      headers: { ...readHeaders(), "Content-Type": "application/json" }, body: JSON.stringify({ csv, format }) }),
  riskHistory: (signal?: AbortSignal) => get<import("./trading-types").HistoricalRisk>(scoped("/api/risk/history"), signal),
  scenarios: (query: string, signal?: AbortSignal) => get<import("./trading-types").ScenarioAnalysis>(scoped(`/api/risk/scenarios?${query}`), signal),
  risk: (signal?: AbortSignal) => get<Risk>(scoped("/api/risk"), signal),
  /** The risk read with its spot x vol grid recomputed under other smile dynamics. */
  riskScenarios: (dynamics: import("./trading-types").SmileDynamics, signal?: AbortSignal) =>
    get<Risk>(scoped(`/api/risk?dynamics=${dynamics}`), signal),
  riskProfile: (query: RiskProfileQuery, signal?: AbortSignal) => get<RiskProfile>(scoped(riskProfilePath(query)), signal),
  hedges: (target: HedgeTarget, scope: string, utilisation: number, signal?: AbortSignal) =>
    get<HedgeSuggestions>(scoped(`/api/risk/hedges?${new URLSearchParams({ target, scope, ...(utilisation < 1 ? { utilisation: String(utilisation) } : {}) })}`), signal),
  order: (id: string, signal?: AbortSignal) => get<OrderResponse>(scoped(`/api/orders/${encodeURIComponent(id)}`), signal),
  submitOrder: (order: NewOrder, mode: WriteMode) => accountWrite<SubmitOrderResponse>(scoped("/api/orders"), "POST", mode, order),
  cancelOrder: (id: string, mode: WriteMode) => accountWrite<OrderResponse>(scoped(`/api/orders/${encodeURIComponent(id)}`), "DELETE", mode),
  modifyOrder: (id: string, change: OrderChange, mode: WriteMode) => accountWrite<SubmitOrderResponse>(scoped(`/api/orders/${encodeURIComponent(id)}`), "PUT", mode, change),
  cancelAllOrders: (underlying: string | null, mode: WriteMode) => accountWrite<CancelAllResponse>(scoped("/api/orders/cancel"), "POST", mode, underlying ? { underlying } : {}),
  previewFlatten: (underlying: string | null, mode: WriteMode, pricing?: FlattenPricing) => previewWrite<FlattenPreview>(scoped("/api/positions/close/preview"), "POST", mode, { ...(underlying ? { underlying } : {}), ...pricing }),
  /** Cancel the listed orders in one transaction, such as both exits of a pair. */
  cancelOrders: (ids: string[], mode: WriteMode) => accountWrite<CancelAllResponse>(scoped("/api/orders/cancel"), "POST", mode, { orders: ids } satisfies CancelRequest),
  closePositions: (underlying: string | null, mode: WriteMode, pricing?: FlattenPricing) => accountWrite<ClosePositionsResponse>(scoped("/api/positions/close"), "POST", mode, { ...(underlying ? { underlying } : {}), ...pricing }),
  journalCsvUrl: (kind: "trades" | "fills", from = "", to = "", attempt: "current" | "all" = "all") => {
    const query = new URLSearchParams()
    if (from) query.set("from", from)
    if (to) query.set("to", to)
    if (kind === "trades") query.set("attempt", attempt)
    return routed(scoped(`/api/${kind}.csv${query.size ? `?${query}` : ""}`))
  },
  alerts: (signal?: AbortSignal) => get<AlertsResponse>(scoped("/api/alerts"), signal),
  createAlert: (alert: AlertRequest, mode: WriteMode) => accountWrite<AlertResponse>(scoped("/api/alerts"), "POST", mode, alert),
  deleteAlert: (id: string, mode: WriteMode) => accountWrite<AlertDeleted>(scoped(`/api/alerts/${encodeURIComponent(id)}`), "DELETE", mode),
  annotateDay: (day: string, note: Pick<DayNote, "plan" | "review">, mode: WriteMode) =>
    accountWrite<{ account_version: string; day: string; note: DayNote }>(scoped(`/api/days/${encodeURIComponent(day)}/note`), "PUT", mode, note),
  annotateTrade: (id: string, note: TradeNote, mode: WriteMode) => accountWrite<TradeNoteResponse>(scoped(`/api/trades/${encodeURIComponent(id)}/note`), "PUT", mode, note),
  /** Joins the open round trips' trades into one whole trade, or takes each out of its trade. */
  groupTrades: (trades: string[], together: boolean, mode: WriteMode) =>
    accountWrite<GroupResponse>(scoped(together ? "/api/trades/group" : "/api/trades/ungroup"), "POST", mode, { trades }),
  exercise: (symbol: string, quantity: number, mode: WriteMode) => accountWrite<Portfolio>(scoped("/api/positions/exercise"), "POST", mode, { symbol, quantity }),
  abandon: (symbol: string, mode: WriteMode) => accountWrite<Portfolio>(scoped("/api/positions/abandon"), "POST", mode, { symbol }),
  exerciseInstruction: (symbol: string, doNotExercise: boolean, mode: WriteMode) =>
    accountWrite<Portfolio>(scoped("/api/positions/instruction"), "POST", mode, { symbol, do_not_exercise: doNotExercise }),
  tradeStock: (symbol: string, side: Side, shares: number, mode: WriteMode) =>
    accountWrite<Portfolio>(scoped("/api/stocks/trade"), "POST", mode, { symbol, side, shares }),
  previewStock: (symbol: string, side: Side, shares: number, mode: WriteMode) =>
    previewWrite<StockPreview>(scoped("/api/stocks/trade/preview"), "POST", mode, { symbol, side, shares }),
  stockOrders: (signal?: AbortSignal) => get<StockOrdersResponse>(scoped("/api/stocks/orders?status=all"), signal),
  placeStockOrder: (order: StockOrderRequest, mode: WriteMode) => accountWrite<StockOrderResponse>(scoped("/api/stocks/orders"), "POST", mode, order),
  previewStockOrder: (order: StockOrderRequest, mode: WriteMode) => previewWrite<StockPreview>(scoped("/api/stocks/orders/preview"), "POST", mode, order),
  cancelStockOrder: (id: string, mode: WriteMode) => accountWrite<StockOrderResponse>(scoped(`/api/stocks/orders/${encodeURIComponent(id)}`), "DELETE", mode),
  closeStock: (symbol: string, shares: number | null, mode: WriteMode) =>
    accountWrite<Portfolio>(scoped("/api/stocks/close"), "POST", mode, shares == null ? { symbol } : { symbol, shares }),
  reloadTokens: (mode: WriteMode) => write<TokenReloadResponse>("/api/tokens/reload", "POST", mode, {}),
  updateLimits: (expected_revision: string, limits: Limits, mode: WriteMode) => accountWrite<Risk>(scoped("/api/risk/limits"), "PUT", mode, { expected_revision, limits }),
  setKill: (action: "trip" | "reset", reason: string, mode: WriteMode) => accountWrite<KillResponse>(scoped("/api/risk/kill"), "POST", mode, { action, reason }),
  settle: (symbol: string, value: Money, mode: WriteMode) => accountWrite<SettlementResponse>(scoped("/api/settlements"), "POST", mode, { symbol, value }),
  account: (signal?: AbortSignal) => get<Account>(scoped("/api/account"), signal),
  trades: (status: "open" | "closed" | "all" = "all", attempt: "current" | "all" = "current", signal?: AbortSignal) =>
    get<TradesResponse>(scoped(`/api/trades?status=${status}&attempt=${attempt}`), signal),
  plans: (signal?: AbortSignal) => get<PlansResponse>("/api/plans", signal),
  accounts: (signal?: AbortSignal, archived = false) => get<AccountsResponse>(`/api/accounts${archived ? "?archived=true" : ""}`, signal),
  liveAccounts: (signal?: AbortSignal) => request<AccountsResponse>("/api/accounts?archived=true", { signal, headers: readHeaders() }),
  updateAccount: (id: string, request: UpdateAccountRequest, mode: WriteMode) => write<UpdateAccountResponse>(`/api/accounts/${encodeURIComponent(id)}`, "PATCH", mode, request),
  deleteAccount: (id: string, mode: WriteMode) => write<DeleteAccountResponse>(`/api/accounts/${encodeURIComponent(id)}`, "DELETE", mode),
  createAccount: (request: CreateAccountRequest, mode: WriteMode) => write<CreateAccountResponse>("/api/accounts", "POST", mode, request),
  accountGroups: (signal?: AbortSignal) => request<AccountGroupsResponse>("/api/account-groups", { signal, headers: readHeaders() }),
  putAccountGroup: (name: string, group: AccountGroupInput, mode: WriteMode) => write<AccountGroup>(`/api/account-groups/${encodeURIComponent(name)}`, "PUT", mode, group),
  deleteAccountGroup: (name: string, mode: WriteMode) => write<AccountGroupDeleted>(`/api/account-groups/${encodeURIComponent(name)}`, "DELETE", mode),
  /** One order to every account of a group, each its own submission; never scoped to the active account. */
  copyOrder: (group: string, order: NewOrder, mode: WriteMode) => write<CopyOrderResponse>("/api/orders/copy", "POST", mode, { group, order }),
  previewCopyOrder: (group: string, order: NewOrder, mode: WriteMode) => write<CopyOrderResponse>("/api/orders/copy/preview", "POST", mode, { group, order }),
  resetAccount: (request: ResetRequest, mode: WriteMode) => accountWrite<Account>(scoped("/api/account/reset"), "POST", mode, request),
  transferCash: (client_id: string, amount: Money, mode: WriteMode) => accountWrite<Account>(scoped("/api/account/cash-flows"), "POST", mode, { client_id, amount }),
  haltUnderlying: (symbol: string, minutes: number, mode: WriteMode) => accountWrite<Account>(scoped("/api/market/halt"), "POST", mode, { symbol, minutes }),
  requestPayout: (amount: Money, mode: WriteMode) => accountWrite<Account>(scoped("/api/account/payout"), "POST", mode, { amount }),
  status: (signal?: AbortSignal) => get<Status>("/api/status", signal),
  series: (symbol: string, signal?: AbortSignal) => get<VolatilitySeries>(`${underlying(symbol)}/series?interval=1d&fields=mfiv30,atm30,rr25,bf25,ratio9_30,ratio30_93,rv21,proxy_iv30,vix,vix_minus_mfiv`, signal),
  briefSeries: (symbol: string, now: number, signal?: AbortSignal) => get<VolatilitySeries>(`${underlying(symbol)}/series?interval=1d&fields=mfiv30,atm30,rr25&from=${Math.floor(now / 1000) - 21 * 86400}&to=${Math.floor(now / 1000)}`, signal),
  volatility: (symbol: string, signal?: AbortSignal) => get<Volatility>(scoped(`${underlying(symbol)}/volatility`), signal),
  surfaceHistory: (symbol: string, signal?: AbortSignal) => get<import("./types").SurfaceHistory>(`${underlying(symbol)}/surface-history?compare=true`, signal),
  volatilityScanner: (signal?: AbortSignal) => get<import("./types").VolatilityScanner>("/api/volatility/scanner", signal),
  calendarEvents: (signal?: AbortSignal) => request<{ events: import("./trading-types").PlanEvent[] }>("/api/calendar/events", { signal, headers: readHeaders() }),
  summary: (symbol: string, signal?: AbortSignal) => get<Summary>(`${underlying(symbol)}/summary`, signal),
  chain: (symbol: string, expiry: string, window: number, signal?: AbortSignal) =>
    get<Chain>(`${underlying(symbol)}/chain?expiry=${encodeURIComponent(expiry)}&window=${window}`, signal),
  exposure: (symbol: string, expiries: number, window: number, signal?: AbortSignal,
    convention: ExposureConvention = "long_calls_short_puts", slice: ExposureSlice = "all") =>
    get<ExposureMatrix>(`${underlying(symbol)}/exposure?expiries=${expiries}&window=${window}&convention=${convention}&slice=${slice}`, signal),
  /** sabrBeta adds the optional SABR overlay: a fixed beta in [0, 1], or "fit". */
  surface: (symbol: string, expiries: number, window: number, signal?: AbortSignal, sabrBeta?: number | "fit") =>
    get<Surface>(`${underlying(symbol)}/surface?expiries=${expiries}&window=${window}${sabrBeta == null ? "" : `&sabr_beta=${sabrBeta}`}`, signal),
  scenarioPacks: (signal?: AbortSignal) => get<{ packs: ScenarioPack[] }>("/api/replay/packs", signal),
  importScenarioPack: (pack: ScenarioPack | string, mode: WriteMode) => write<ScenarioPack>("/api/replay/packs", "POST", mode, pack, typeof pack === "string"),
  downloadScenarioPack: (id: string) => downloadFile(`/api/replay/packs/${encodeURIComponent(id)}`, `${id}-pack.json`),
  startScenarioPack: (pack: string, mode: WriteMode) => write<ReplayResult>("/api/replay", "POST", mode, { pack, paused: true }),
  replayFromTrade: (id: string, trade: string, mode: WriteMode) => write<ReplayResult>("/api/replay", "POST", mode, { replay_from: id, trade }),
  replay: (signal?: AbortSignal) => get<ReplayListing>("/api/replay", signal),
  startReplay: (source: ReplaySource, speed: number, mode: WriteMode, options: ReplayStart = {}) =>
    write<{ replay: ReplayState }>("/api/replay", "POST", mode, { ...source, speed, ...options }),
  /** Continues a saved run a crash interrupted, paused where it stopped. */
  resumeReplay: (id: string, speed: number, mode: WriteMode) => write<{ replay: ReplayState }>("/api/replay", "POST", mode, { resume: id, speed }),
  restartReplay: (id: string, at: string | undefined, mode: WriteMode, options: { speed?: number; paused?: boolean } = {}) =>
    write<ReplayResult>("/api/replay", "POST", mode, { restart: id, ...(at ? { at } : {}), ...options }),
  verifyReplay: (id: string, mode: WriteMode) => write<RunVerification>(`/api/replay/history/${encodeURIComponent(id)}/verify`, "POST", mode, {}),
  replayVerification: (id: string, signal?: AbortSignal) => get<RunVerification>(`/api/replay/history/${encodeURIComponent(id)}/verify`, signal),
  downloadVerificationReceipt: (id: string) => downloadFile(`/api/replay/history/${encodeURIComponent(id)}/verify?format=receipt`, `${id}-verification.json`),
  deleteReplay: (id: string, mode: WriteMode) => write<{ deleted: string }>(`/api/replay/history/${encodeURIComponent(id)}`, "DELETE", mode),
  controlReplay: (change: ReplayControl, mode: WriteMode) =>
    write<ReplayResult>("/api/replay", "PUT", mode, change),
  stopReplay: (mode: WriteMode) => write<{ replay: null }>("/api/replay", "DELETE", mode),
  optimizer: (symbol: string, query: StrategySearchQuery, signal?: AbortSignal) => get<StrategySearch>(optimizerPath(symbol, query), signal),
  probability: (symbol: string, days: number[], prices: number[], signal?: AbortSignal) =>
    get<Probability>(`${underlying(symbol)}/probability?days=${days.join(",")}${prices.length ? `&prices=${prices.join(",")}` : ""}`, signal),
  flow: (symbol: string, query: FlowQuery, signal?: AbortSignal) => get<Flow>(flowPath(symbol, query), signal),
  earnings: (symbol: string, signal?: AbortSignal) => get<EarningsHistory>(`/api/earnings?symbol=${encodeURIComponent(symbol)}`, signal),
  importEarnings: (csv: string, mode: WriteMode) => write<EarningsImport>("/api/earnings/import", "POST", mode, { csv }),
  analysisPortfolios: (signal?: AbortSignal) => get<AnalysisPortfolios>("/api/analysis/portfolios", signal),
  analysisPortfolio: (id: string, signal?: AbortSignal) => get<AnalysisPortfolio>(`/api/analysis/portfolios/${encodeURIComponent(id)}`, signal),
  importPortfolio: (name: string, csv: string, format: AnalysisFormat, mode: WriteMode) =>
    write<AnalysisPortfolio>("/api/analysis/portfolios", "POST", mode, { name, csv, format }),
  deletePortfolio: (id: string, mode: WriteMode) => write<{ id: string; deleted: true }>(`/api/analysis/portfolios/${encodeURIComponent(id)}`, "DELETE", mode),
  analysisProfile: (id: string, query: { underlying?: string; days?: number[] }, signal?: AbortSignal) => {
    const params = new URLSearchParams()
    if (query.underlying) params.set("underlying", query.underlying)
    if (query.days?.length) params.set("days", query.days.join(","))
    return get<AnalysisProfile>(`/api/analysis/portfolios/${encodeURIComponent(id)}/risk/profile${params.size ? `?${params}` : ""}`, signal)
  },
  analysisGrid: (id: string, signal?: AbortSignal) => get<AnalysisGrid>(`/api/analysis/portfolios/${encodeURIComponent(id)}/risk/grid`, signal),
  analysisStress: (id: string, signal?: AbortSignal) => get<AnalysisStress>(`/api/analysis/portfolios/${encodeURIComponent(id)}/risk/stress`, signal),
  analysisVar: (id: string, signal?: AbortSignal) => get<AnalysisVar>(`/api/analysis/portfolios/${encodeURIComponent(id)}/risk/var`, signal),
  candles: (symbol: string, interval: CandleInterval, limit: number, signal?: AbortSignal) =>
    get<Candles>(`${underlying(symbol)}/candles?interval=${interval}&limit=${limit}`, signal),
}
