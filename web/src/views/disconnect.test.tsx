// @vitest-environment jsdom
import { QueryClientProvider, type QueryClient } from "@tanstack/react-query"
import { act, type ReactNode } from "react"
import { createRoot, type Root } from "react-dom/client"
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest"
import { LiveProvider } from "../api/live"
import { createQueryClient } from "../api/query-client"
import type { NewOrder } from "../api/trading-types"
import { account, chain, expiry, order, plans, portfolio, risk, selection, status, summary, time, trades } from "../test/trading-fixtures"
import { AnalyzeView } from "./AnalyzeView"
import { ChainView } from "./ChainView"
import { DashboardView } from "./DashboardView"
import { ExposureView } from "./ExposureView"
import { FlowView } from "./FlowView"
import { JournalView } from "./JournalView"
import { PayoutsView } from "./PayoutsView"
import { PlaybooksView } from "./PlaybooksView"
import { RulesView } from "./RulesView"
import { SmileView } from "./SmileView"

vi.mock("../components/PriceChart", () => ({ PriceChart: () => null }))

// What a page does when its connection to openportd stops: the real provider, query client
// and views, over a scripted socket and server.
class Socket {
  static all: Socket[] = []
  onopen?: () => void; onclose?: () => void; onmessage?: (event: { data: string }) => void
  closed = false
  constructor() { Socket.all.push(this) }
  close() { this.closed = true }
}
// Hand-made payloads in the server's shapes, for the pages below; none is market data.
const level = { flip: 7000, positive_wall: 7100, negative_wall: 6900 }
const totals = { call_net: 0, put_net: 0, net: 0, bought: 0, sold: 0, unclassified: 0, contracts: 0, prints: 0 }
const payloads: Record<string, unknown> = {
  surface: { symbol: "SPX", spot: 7000, as_of: time, version: 1, calendar_violations: [],
    expiries: [{ id: expiry.id, expiry: expiry.expiry, days: 23, forward: 7000, atm_iv: .2, svi: null, points: [] }] },
  exposure: { symbol: "SPX", spot: 7000, as_of: time, version: 1, convention: "long_calls_short_puts", slice: "all", strikes: [6900, 7100],
    expiries: [{ id: expiry.id, expiry: expiry.expiry, days: 23, gex: [-1, 2], vex: [-1, 2], dex: [1, 2], cex: [-1, 2], vomex: [-1, 2] }], total_gex: [-1, 2],
    exposure: { gex: 1, vex: 1, dex: 1, cex: 1, vomex: 1, gamma_flip: 7000, call_wall: 7100, put_wall: 6900, oi_coverage: 1, available: true, unavailable_reason: null,
      levels: { gex: level, vex: level, dex: level, cex: level, vomex: level } } },
  flow: { symbol: "SPX", provider: "test", trades: true, source: "feed", message: null, as_of: time, block_size: 100, capacity: 10, retained: 0, total: 0, evicted: 0,
    dropped_trades: 0, matched: 0, totals, expiries: [], strikes: [], prints: [], model: "model" },
  trades: { account_version: "17", attempt: 1, trades, day_notes: {} },
  plans: { plans },
  risk,
  playbooks: { definitions: {}, modes: {}, staged: [], auto_allowed: true },
}
let root: Root, host: HTMLDivElement, client: QueryClient
/** Nothing answers; the server is lost once it has an order; only its data requests fail. */
let down: boolean, loseOrder: boolean, failData: boolean
let version: number, spot: number, orders: NewOrder[]
const underlying = () => ({ ...status.underlyings[0]!, spot, version, as_of: time })
const tick = (more: object = {}) => JSON.stringify({ type: "tick", trading: { ...status.trading, account_version: String(version) },
  underlyings: [underlying()], engine: status.engine, feed: status.feed, ...more })
const json = (body: unknown, code = 200) => new Response(JSON.stringify(body), { status: code })
beforeEach(() => {
  vi.useFakeTimers({ now: Date.parse(time) })
  vi.stubGlobal("IS_REACT_ACT_ENVIRONMENT", true)
  vi.stubGlobal("matchMedia", () => ({ matches: true, addEventListener() {}, removeEventListener() {} }))
  vi.stubGlobal("ResizeObserver", class { observe() {} disconnect() {} })
  vi.stubGlobal("WebSocket", Socket)
  Object.defineProperty(HTMLElement.prototype, "scrollIntoView", { configurable: true, value() {} })
  Socket.all = []; down = loseOrder = failData = false; version = 1; spot = 7000; orders = []
  localStorage.clear()
  vi.stubGlobal("fetch", vi.fn(async (path: string, init?: RequestInit) => {
    if (down) throw new TypeError("Failed to fetch")
    const at = path.split("?")[0]!
    if (at === "/api/orders" && init?.method === "POST") {
      orders.push(JSON.parse(String(init.body)) as NewOrder)
      if (loseOrder) { down = true; throw new TypeError("Failed to fetch") }
      return json({ account_version: "18", order: { ...order, status: "filled", filled_quantity: 5 }, fills: [] })
    }
    if (at === "/api/status") return json({ ...status, underlyings: [underlying()], trading: { ...status.trading, account_version: String(version) } })
    if (at === "/api/replay") return json({ recordings: [], replay: null })
    if (failData) return json({ error: { code: "UNAVAILABLE", message: "The server is busy." } }, 503)
    if (at.includes("/chain")) return json({ ...chain, spot })
    if (at === "/api/account") return json({ ...account, rules: { ...account.rules, buy_only: false } })
    if (at === "/api/portfolio") return json({ ...portfolio, positions: [] })
    if (at === "/api/orders") return json({ account_version: "17", orders: [] })
    if (at === "/api/underlyings/SPX/summary") return json({ ...summary, spot })
    const payload = payloads[at.split("/").at(-1)!]
    if (payload) return json(payload)
    return json({}, 404)
  }))
  host = document.createElement("div"); document.body.append(host); root = createRoot(host); client = createQueryClient()
})
afterEach(async () => {
  await act(async () => root.unmount()); client.clear(); host.remove()
  vi.restoreAllMocks(); vi.unstubAllGlobals(); vi.useRealTimers()
})
const wait = (ms: number) => act(async () => { await vi.advanceTimersByTimeAsync(ms) })
const socket = () => Socket.all.at(-1)!
const send = (message = tick()) => act(async () => socket().onmessage!({ data: message }))
/** The server's once-a-second tick, each with a new data version. */
async function run(seconds: number, more?: object) { for (let i = 0; i < seconds; i++) { version++; await send(tick(more)); await wait(1_000) } }
async function open() { await act(async () => socket().onopen!()); await send(); await wait(50) }
async function start(children: ReactNode = <ChainView symbol="SPX" expiry={selection.expiry.id} onExpiry={() => {}} />) {
  await act(async () => root.render(<QueryClientProvider client={client}><LiveProvider>{children}</LiveProvider></QueryClientProvider>))
  await wait(10); await open()
}
const button = (name: string) => [...host.querySelectorAll("button")].find((b) => b.textContent === name || b.getAttribute("aria-label")?.startsWith(name))
async function click(name: string) { expect(button(name), name).toBeDefined(); await act(async () => button(name)!.click()) }
const ticket = () => host.querySelector('aside[aria-label="Order ticket"]')
const field = (name: string) => [...host.querySelectorAll("label")].find((l) => l.textContent?.startsWith(name))?.querySelector("input")
async function type(name: string, value: string) {
  const input = field(name)!
  await act(async () => { Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value")!.set!.call(input, value); input.dispatchEvent(new Event("input", { bubbles: true })) })
}
const submit = () => act(async () => { ticket()!.querySelector("form")!.dispatchEvent(new Event("submit", { bubbles: true, cancelable: true })) })
const banner = () => host.querySelector('[role="alert"]')?.textContent ?? ""

describe("a socket that goes silent without closing", () => {
  it("is closed and reopened after ten seconds, and the page says so meanwhile", async () => {
    await start()
    await run(3)
    const silent = socket()
    await wait(9_000)
    expect(silent.closed).toBe(false)
    expect(banner()).toBe("")
    await wait(2_000)
    expect(silent.closed).toBe(true)
    expect(banner()).toContain("The live connection to openportd dropped")
    expect(Socket.all).toHaveLength(2)
    await open()
    expect(banner()).toBe("")
  })
  it("is left alone while a replay is paused, whose live ticks still come", async () => {
    await start()
    const replay = { id: "run", file: "demo", provider: "demo", symbols: [], started: null, delay_seconds: 0, speed: 0, paused: true, finished: false, time }
    for (let i = 0; i < 30; i++) { await send(); await send(tick({ type: "replay_tick", replay })); await wait(1_000) }
    expect(Socket.all).toHaveLength(1)
    expect(banner()).toBe("")
  })
  it("is not judged in a hidden tab, nor on the time one spent there", async () => {
    await start()
    const visibility = vi.spyOn(document, "visibilityState", "get").mockReturnValue("hidden")
    await wait(120_000)
    expect(Socket.all).toHaveLength(1)
    visibility.mockReturnValue("visible")
    await act(async () => document.dispatchEvent(new Event("visibilitychange")))
    await wait(8_000)
    expect(Socket.all).toHaveLength(1)
    await wait(4_000)
    expect(Socket.all).toHaveLength(2)
  })
})

describe("an open ticket", () => {
  const typed = () => [button("Sell")?.getAttribute("aria-checked"), field("Quantity")?.value, field("Limit price")?.value]
  it("keeps what was typed while openportd cannot be reached, and after it is back", async () => {
    await start()
    await click("buy 7000 call at ask"); await click("Sell"); await type("Quantity", "5"); await type("Limit price", "4.90")
    // Older than the last tick by several versions, as status polls are.
    await run(8)
    expect(typed()).toEqual(["true", "5", "4.90"])
    down = true
    await act(async () => socket().onclose!())
    for (let i = 0; i < 8; i++) { await wait(500); expect(typed()).toEqual(["true", "5", "4.90"]) }
    expect(banner()).toContain("Lost the connection to openportd")
    down = false; version++
    await wait(4_000); await open(); await run(3)
    expect(typed()).toEqual(["true", "5", "4.90"])
    expect(banner()).toBe("")
  })
  it("retries an order whose answer was lost with the connection under the same ID", async () => {
    await start()
    await click("buy 7000 call at ask"); await type("Quantity", "5")
    await run(8)
    loseOrder = true
    await submit(); await wait(20)
    await act(async () => socket().onclose!())
    await wait(4_000)
    expect(button("Retry same order")).toBeDefined()
    down = loseOrder = false; version++
    await wait(4_000); await open(); await run(2)
    await click("Retry same order"); await submit(); await wait(50)
    expect(orders.length).toBeGreaterThan(1)
    expect(new Set(orders.map((o) => o.client_order_id)).size).toBe(1)
    expect(ticket()!.textContent).toContain("filled")
  })
  it("arms a crossing from the current spot, not the one the quote was picked at", async () => {
    await start()
    await click("buy 7000 call at ask"); await click("When SPX crosses")
    spot = 7050
    await run(2)
    // A pull-back from 7050: armed as "at or above" it would be true at once.
    await type("SPX level", "7020")
    await submit(); await wait(50)
    expect(orders[0]!.trigger).toEqual({ source: "underlying", direction: "at_or_below", level: "7020" })
  })
  it("stays, saying the page is not updating, while a newer version's requests fail", async () => {
    await start()
    await click("buy 7000 call at ask"); await type("Quantity", "5")
    failData = true
    version++; await send(); await wait(3_000)
    expect(field("Quantity")?.value).toBe("5")
    expect(host.textContent).toContain("Showing the last data received; its update failed: The server is busy.")
    failData = false
    await run(2)
    expect(host.textContent).not.toContain("its update failed")
  })
})

it.each<[string, ReactNode, string]>([
  ["Analyze", <AnalyzeView symbol="SPX" />, "Include held SPX positions"],
  ["Smile", <SmileView symbol="SPX" />, "Volatility smile"],
  ["Flow", <FlowView symbol="SPX" />, "Time and sales"],
  ["Exposure", <ExposureView symbol="SPX" />, "Net GEX"],
  ["Dashboard", <DashboardView />, "· attempt "],
  ["Rules", <RulesView />, "Evaluation plans"],
  ["Payouts", <PayoutsView />, "Payouts"],
  ["Journal", <JournalView />, "Net P&L (closed)"],
  ["Playbooks", <PlaybooksView />, "Written setups"],
])("%s keeps its last data through a disconnect and a failed update", async (_name, view, shown) => {
  await start(view)
  await run(3)
  expect(host.textContent).toContain(shown)
  failData = true
  version++; await send()
  for (let i = 0; i < 6; i++) { await wait(500); expect(host.textContent).toContain(shown) }
  expect(host.textContent).toContain("its update failed: The server is busy.")
  failData = false
  await run(6)
  expect(host.textContent).not.toContain("its update failed")
  down = true
  await act(async () => socket().onclose!())
  for (let i = 0; i < 8; i++) { await wait(500); expect(host.textContent).toContain(shown) }
  expect(host.textContent).not.toContain("Failed to fetch")
})
