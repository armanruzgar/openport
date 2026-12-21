import { useCallback, useSyncExternalStore } from "react"

export const views = ["chart", "dashboard", "chain", "positions", "orders", "journal", "rules", "playbooks", "payouts", "smile", "exposure", "flow", "replay", "engine", "brief", "backtest", "vol-scanner", "analysis", "analyze"] as const
export type View = (typeof views)[number]
/** Sidebar order; number keys switch between them. */
export const primaryViews = ["dashboard", "chain", "positions", "orders", "journal", "rules", "playbooks", "brief", "payouts", "analysis"] as const satisfies readonly View[]
/** Market analytics sit beside the chain as the Trade page's tabs. */
export const tradeViews = ["chain", "analyze", "smile", "exposure", "vol-scanner", "flow"] as const satisfies readonly View[]
/** Pages that exist only with a paper-trading server. */
export const accountViews: readonly View[] = ["dashboard", "positions", "orders", "journal", "rules", "playbooks", "payouts"]
/** Sidebar pages that apply: account pages need trading, and Payouts is shown only when offered. */
export function navigableViews(trading: boolean, payouts: boolean): View[] {
  return primaryViews.filter((v) => (trading || !accountViews.includes(v)) && (v !== "payouts" || payouts))
}
/** Links from before the simulator redesign keep working. A map, so "constructor" or "__proto__" is no alias. */
const aliases: ReadonlyMap<string, View> = new Map<string, View>([["portfolio", "positions"]])

export interface Route {
  symbol: string | null
  view: View
  expiry: string | null
}

/// "#/SPX/chain/2026-10-05PM" <-> { symbol, view, expiry }, and "#/chain" before any
/// symbol is known. Keeping state in the hash makes every screen linkable and survives a reload.
export function parseRoute(hash: string): Route {
  const parts = hash.replace(/^#\/?/, "").split("/")
  if (parts.length === 1 && (views as readonly string[]).includes(parts[0]!)) return { symbol: null, view: parts[0] as View, expiry: null }
  const [symbol, view = "", expiry] = parts
  try {
    return {
      symbol: symbol ? decodeURIComponent(symbol).toUpperCase() : null,
      view: (views as readonly string[]).includes(view) ? (view as View) : aliases.get(view) ?? "dashboard",
      expiry: expiry ? decodeURIComponent(expiry) : null,
    }
  } catch {
    return { symbol: null, view: "dashboard", expiry: null }
  }
}

export function formatRoute(route: Route): string {
  // An expiry is a symbol's: without one there is only the page.
  const parts = route.symbol ? [route.symbol, route.view, ...(route.expiry ? [route.expiry] : [])] : [route.view]
  return `#/${parts.map(encodeURIComponent).join("/")}`
}

function subscribe(callback: () => void) {
  window.addEventListener("hashchange", callback)
  return () => window.removeEventListener("hashchange", callback)
}

export function useRoute(): [Route, (patch: Partial<Route>) => void] {
  const hash = useSyncExternalStore(subscribe, () => window.location.hash, () => "")
  const route = parseRoute(hash)
  const navigate = useCallback((patch: Partial<Route>) => {
    const next = { ...parseRoute(window.location.hash), ...patch }
    const target = formatRoute(next)
    if (target !== window.location.hash) window.location.hash = target
  }, [])
  return [route, navigate]
}
