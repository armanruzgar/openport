import { queryOptions, useQuery, useQueryClient, type QueryKey, type UseQueryOptions } from "@tanstack/react-query"
import { useEffect, useRef } from "react"
import { api } from "./client"
import { useHeldQuery } from "./held"
import { useLive } from "./live"

/** `history` is the account's history_version: it moves only when its orders, fills,
 * share fills, dividends, cash flows or settlements change, not with every marked batch.
 * Servers that do not publish one key the history on the account version. */
export function tradingQueries(scope: number, version: string | undefined, enabled: boolean, history: string | undefined = version) {
  // The contract has one account per server and no account ID. A connection
  // epoch isolates potentially different accounts, even when versions repeat.
  const common = { enabled, placeholderData: <T,>(previous: T | undefined, query: { queryKey: readonly unknown[] } | undefined) => sameAccountPlaceholder(previous, query?.queryKey, scope), gcTime: 60_000 }
  return {
    portfolio: queryOptions({ ...common, queryKey: ["trading", scope, "portfolio", version], queryFn: ({ signal }) => api.portfolio(signal) }),
    orders: queryOptions({ ...common, queryKey: ["trading", scope, "orders", version], queryFn: ({ signal }) => api.orders("open", signal) }),
    settlements: queryOptions({ ...common, queryKey: ["trading", scope, "settlements", version], queryFn: ({ signal }) => api.settlements(signal) }),
    // Fills carry nothing that moves with the market, so they wait for the history.
    fills: queryOptions({ ...common, queryKey: ["trading", scope, "fills", history], queryFn: ({ signal }) => api.fills(signal) }),
    // The share fills and dividends the delivery alerts read; trades also carry open
    // trades' marks, so the pages showing them keep `trades` below.
    deliveries: queryOptions({ ...common, queryKey: ["trading", scope, "deliveries", history],
      queryFn: ({ signal }) => api.trades("all", "current", signal) }),
    risk: queryOptions({ ...common, queryKey: ["trading", scope, "risk", version], queryFn: ({ signal }) => api.risk(signal) }),
    account: queryOptions({ ...common, queryKey: ["trading", scope, "account", version], queryFn: ({ signal }) => api.account(signal) }),
    allOrders: queryOptions({ ...common, queryKey: ["trading", scope, "orders-all", version], queryFn: ({ signal }) => api.orders("all", signal) }),
    trades: (attempt: "current" | "all") => queryOptions({ ...common, queryKey: ["trading", scope, "trades", attempt, version],
      queryFn: ({ signal }) => api.trades("all", attempt, signal) }),
    alerts: queryOptions({ ...common, queryKey: ["trading", scope, "alerts", version], queryFn: ({ signal }) => api.alerts(signal) }),
    fillQuality: (attempt: "current" | "all") => queryOptions({ ...common, queryKey: ["trading", scope, "fill-quality", attempt, version],
      queryFn: ({ signal }) => api.fillQuality(attempt, signal) }),
  }
}
export function sameAccountPlaceholder<T>(data: T | undefined, key: readonly unknown[] | undefined, scope: number) {
  return key?.[0] === "trading" && key[1] === scope ? data : undefined
}
function useOptions() {
  const { trading, accountScope } = useLive()
  return tradingQueries(accountScope, trading?.account_version, trading?.enabled === true || trading?.reason?.startsWith("ACCOUNT_DAMAGED:") === true,
    trading?.history_version ?? trading?.account_version)
}
/** The account version ends every key: what comes before it is the question. */
const useTrading = <T, K extends QueryKey>(options: UseQueryOptions<T, Error, T, K>) => useHeldQuery(options, options.queryKey.slice(0, -1))
export function useTradingQueries() {
  const options = useOptions()
  return { portfolio: useTrading(options.portfolio), orders: useTrading(options.orders), fills: useTrading(options.fills), risk: useTrading(options.risk) }
}
export const useAccount = () => useTrading(useOptions().account)
export const usePortfolio = () => useTrading(useOptions().portfolio)
export const useAllOrders = () => useTrading(useOptions().allOrders)
export const useOpenOrders = () => useTrading(useOptions().orders)
export const useSettlements = () => useTrading(useOptions().settlements)
export const useFills = () => useTrading(useOptions().fills)
export const useRisk = () => useTrading(useOptions().risk)
export const useTrades = (attempt: "current" | "all" = "current") => useTrading(useOptions().trades(attempt))
/** The current attempt's trades, refetched only when the account's history changes. */
export const useDeliveries = () => useTrading(useOptions().deliveries)
export const useServerAlerts = () => useTrading(useOptions().alerts)
export const useFillQuality = (attempt: "current" | "all" = "current") => useTrading(useOptions().fillQuality(attempt))
/** Presets never change while the server runs. */
export function usePlans(enabled = true) {
  return useQuery({ queryKey: ["plans"], queryFn: ({ signal }) => api.plans(signal), enabled, staleTime: Infinity })
}
export function useRefreshTrading() {
  const client = useQueryClient()
  return () => Promise.all([
    client.invalidateQueries({ queryKey: ["trading"] }),
    client.invalidateQueries({ queryKey: ["status"] }),
  ])
}
/** Prevent a late mutation response from being rendered for another account, source or replay run. */
export function useTradingSession() {
  const { accountScope } = useLive()
  const current = useRef<number | null>(accountScope)
  current.current = accountScope
  useEffect(() => { current.current = accountScope; return () => { current.current = null } }, [accountScope])
  return () => current.current === accountScope
}
