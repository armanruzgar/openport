// @vitest-environment jsdom
import { QueryClient, QueryClientProvider } from "@tanstack/react-query"
import { act } from "react"
import { createRoot, type Root } from "react-dom/client"
import { afterEach, beforeEach, expect, it, vi } from "vitest"
import { App } from "./App"
import { liveState, useLive } from "./api/live"
import { tradingQueries } from "./api/trading"
import { viewLabels } from "./components/Sidebar"
import { views } from "./lib/route"
import type { Status } from "./api/types"
import { account, fundedAccount, order, portfolio, risk, status } from "./test/trading-fixtures"

vi.mock("./api/live", async (original) => ({ ...await original<typeof import("./api/live")>(), useLive: vi.fn() }))
vi.mock("./charts/useSize", () => ({ useSize: () => [{ current: null }, { width: 700, height: 250 }] }))
vi.mock("./lib/theme", () => ({ useTheme: () => ({ theme: "dark", toggleTheme: vi.fn() }) }))
let host: HTMLDivElement, root: Root, client: QueryClient
beforeEach(() => {
  vi.stubGlobal("IS_REACT_ACT_ENVIRONMENT", true)
  vi.stubGlobal("fetch", vi.fn(() => new Promise(() => {})))
  Object.defineProperty(HTMLDialogElement.prototype, "showModal", { configurable: true, value() { this.open = true } })
  Object.defineProperty(HTMLDialogElement.prototype, "close", { configurable: true, value() { this.open = false } })
  host = document.createElement("div"); document.body.append(host); root = createRoot(host)
  client = new QueryClient({ defaultOptions: { queries: { retry: false, staleTime: Infinity } } })
})
afterEach(async () => {
  await act(async () => root.unmount())
  host.remove(); client.clear(); window.location.hash = ""
  vi.clearAllMocks(); vi.unstubAllGlobals()
})
const draw = () => act(async () => root.render(<QueryClientProvider client={client}><App /></QueryClientProvider>))
const go = (hash: string) => act(async () => { window.location.hash = hash; window.dispatchEvent(new HashChangeEvent("hashchange")) })
const press = (key: string) => act(async () => { window.dispatchEvent(new KeyboardEvent("keydown", { key, cancelable: true })); window.dispatchEvent(new HashChangeEvent("hashchange")) })
/** What is on screen: the page itself, not the message that replaces one that failed to render. */
const page = () => { expect(host.textContent).not.toContain("could not be displayed"); return host }
const titles = () => [...page().querySelectorAll("h1")].map((title) => title.textContent)

it.each(views)("gives the %s page exactly one h1", async (view) => {
  vi.mocked(useLive).mockReturnValue(liveState(status, null, "open"))
  client.setQueryData(tradingQueries(0, "17", true).account.queryKey, view === "payouts" ? fundedAccount : account)
  await go(`#/SPX/${view}`)
  await draw()
  expect(titles()).toHaveLength(1)
  expect(titles()[0]).toContain(viewLabels[view])
})

it("keeps one h1 as pages change, and with Positions and Orders side by side", async () => {
  vi.mocked(useLive).mockReturnValue(liveState(status, null, "open"))
  await go("#/SPX/positions")
  await draw()
  await act(async () => [...host.querySelectorAll("button")].find((b) => b.textContent === "Positions + orders")!.click())
  expect(titles()).toEqual(["Positions"])
  expect([...host.querySelectorAll("h2")].map((title) => title.textContent)).toContain("Orders")
  await go("#/SPX/engine")
  expect(titles()).toEqual(["Status"])
  await go("#/SPX/orders")
  expect(titles()).toEqual(["Orders"])
})

it("writes no empty symbol when a page is chosen before the symbols load, and names it with the next step", async () => {
  vi.mocked(useLive).mockReturnValue(liveState(undefined, null, "connecting"))
  await draw()
  await press("2")
  const early = window.location.hash
  expect(early).not.toContain("//")
  expect(host.querySelector('[aria-current="page"]')?.textContent).toContain(viewLabels[views.find((v) => early.endsWith(v))!])
  vi.mocked(useLive).mockReturnValue(liveState(status, null, "open"))
  await draw()
  await press("4")
  expect(window.location.hash).toBe("#/SPX/orders")
})

it.each([
  ["null", null, null], ["the clock's zero", "1970-01-01T00:00:00.000Z", "1970-01-01"],
])("says there is no data yet, never 1969, while a server without any market data sends %s for its times", async (_, time, day) => {
  const quiet = { ...status, feed: { ...status.feed, updated: time }, underlyings: status.underlyings.map((u) => ({ ...u, spot: null, as_of: time })) } as Status
  vi.mocked(useLive).mockReturnValue(liveState(quiet, null, "open"))
  const { evaluation } = fundedAccount
  const keys = tradingQueries(0, "17", true)
  client.setQueryData(keys.account.queryKey, { ...fundedAccount, time, attempts: [], evaluation: { ...evaluation, started: time, day, cycle_started: time, days: [], payouts: [] } })
  client.setQueryData(keys.portfolio.queryKey, { ...portfolio, time, positions: [] })
  client.setQueryData(keys.risk.queryKey, { ...risk, time })
  client.setQueryData(keys.allOrders.queryKey, { account_version: "17", orders: time ? [{ ...order, status: "rejected", accepted_at: time, ended_at: time }] : [] })
  client.setQueryData(["trading", 0, "equity", "17"], { samples: [], error: null })
  await draw()
  for (const view of views) {
    await go(`#/SPX/${view}`)
    expect(page().innerHTML, view).not.toMatch(/\b19(69|70)\b|Invalid Date/)
  }
  await go("#/SPX/dashboard")
  expect(host.textContent).toContain("attempt 3 · no market data yet")
  for (const label of ["Started", "Updated"]) expect(host.textContent).toContain(`${label}No data yet`)
  const days = host.querySelector<HTMLSelectElement>('select[aria-label="Equity day"]')!
  expect([days.disabled, days.textContent]).toEqual([true, "No data yet"])
  await go("#/SPX/engine")
  expect(host.textContent).toContain("Updatedno data yet")
  await go("#/SPX/payouts")
  expect(host.textContent).toContain("no market data yet")
  await go("#/SPX/positions")
  expect(host.textContent).toContain("No market data yet")
})
