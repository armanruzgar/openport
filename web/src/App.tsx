import { useQueryClient } from "@tanstack/react-query"
import { useCallback, useEffect, useState } from "react"
import { marketTime, useLive } from "./api/live"
import { useAccount } from "./api/trading"
import type { Summary } from "./api/types"
import { AlertWatcher, Toasts } from "./components/Alerts"
import { WatchOnlyNotice, WriteAccess } from "./components/TradingControls"
import { AccountStorageBanner } from "./components/AccountStorageBanner"
import { Header } from "./components/Header"
import { DemoPrompt } from "./components/DemoPrompt"
import { CircuitBreakerBanner } from "./components/CircuitBreakerBanner"
import { UpdateNotice } from "./components/UpdateNotice"
import { ReplayBanner } from "./components/ReplayBanner"
import { Welcome, welcome } from "./components/Welcome"
import { Sidebar, viewLabels } from "./components/Sidebar"
import { Empty, PageTitles } from "./components/ui"
import { ErrorBoundary } from "./components/ErrorBoundary"
import { shortcutAllowed } from "./lib/keyboard"
import { HotkeyHelp, Popout, Workspaces } from "./components/TerminalTools"
import { SymbolSearch, Watchlist } from "./components/Watchlist"
import { ChartView } from "./views/ChartView"
import { payoutsVisible } from "./lib/payouts"
import { accountViews, navigableViews, useRoute, type Route } from "./lib/route"
import { matchingPayload } from "./lib/payload"
import { defaultExpiry } from "./lib/expiry"
import { BriefView } from "./views/BriefView"
import { DashboardView } from "./views/DashboardView"
import { EngineView } from "./views/EngineView"
import { AnalysisView } from "./views/AnalysisView"
import { BacktestView } from "./views/BacktestView"
import { PlaybooksView } from "./views/PlaybooksView"
import { JournalView } from "./views/JournalView"
import { OrdersView } from "./views/OrdersView"
import { PayoutsView } from "./views/PayoutsView"
import { PositionsView } from "./views/PositionsView"
import { ReplayView } from "./views/ReplayView"
import { RulesView } from "./views/RulesView"
import { TradeView } from "./views/TradeView"

export function App() {
  const [route, setRoute] = useRoute()
  const live = useLive()
  const queryClient = useQueryClient()
  const [help, setHelp] = useState(false)
  const [search, setSearch] = useState(false)
  const [split, setSplit] = useState(false)
  const [menu, setMenu] = useState(false)
  const closeMenu = useCallback(() => setMenu(false), [])
  const [titles, setTitles] = useState(0)
  const claimTitle = useCallback(() => { setTitles((n) => n + 1); return () => setTitles((n) => n - 1) }, [])
  const storage = live.accounts.find((account) => account.id === live.account)
  const symbols = (live.tick?.underlyings ?? live.status?.underlyings ?? []).map((u) => u.symbol)
  const symbol = route.symbol && symbols.includes(route.symbol) ? route.symbol : (symbols[0] ?? null)
  // A link without a symbol shows the first one, and says so once the trader moves from it.
  const navigate = useCallback((patch: Partial<Route>) => setRoute(route.symbol || !symbol ? patch : { symbol, ...patch }), [setRoute, route.symbol, symbol])
  const payouts = payoutsVisible(useAccount().data)
  // Account pages need a paper-trading server; analytics-only servers land on Trade.
  const view = accountViews.includes(route.view) && !live.trading ? "chain"
    : route.view === "payouts" && !payouts ? "dashboard" : route.view
  const pages = navigableViews(live.trading != null, payouts)

  useEffect(() => { document.title = `${viewLabels[view]} · OpenPort` }, [view])

  // Number keys switch between the sidebar's pages; left/right step through expiries on the chain.
  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      const target = event.target instanceof Element ? event.target : null
      if (!shortcutAllowed(event, true)) return
      if ((event.metaKey || event.ctrlKey) && event.key.toLowerCase() === "k") {
        event.preventDefault(); setSearch(true); return
      }
      if (event.metaKey || event.ctrlKey) return
      if (event.key === "?") { event.preventDefault(); setHelp(true); return }
      // Radio groups, tab lists and the chain move with their own arrow keys. A plain button
      // keeps focus after a mouse click (the sidebar page just chosen, say): digits still
      // switch pages from it, and only the arrows stay its own.
      if (target?.closest('[role="radiogroup"], [role="tablist"], [data-chain]')) return
      const next = pages[Number(event.key) - 1]
      if (next) {
        event.preventDefault()
        navigate({ view: next })
        return
      }
      if (target?.closest("button")) return
      if ((event.key === "ArrowLeft" || event.key === "ArrowRight") && symbol && view === "chain") {
        // Step from what the chain shows: the last summary loaded, while the new version's loads,
        // and the default expiry once the route's has rolled off.
        const latest = queryClient.getQueryCache().findAll({ queryKey: ["summary", symbol] })
          .filter((query) => query.state.data !== undefined).sort((a, b) => b.state.dataUpdatedAt - a.state.dataUpdatedAt)[0]
        const summary = matchingPayload(latest?.state.data as Summary | undefined, symbol)
        const ids = summary?.expiries.map((e) => e.id) ?? []
        if (ids.length === 0) return
        const current = route.expiry && ids.includes(route.expiry) ? route.expiry
          : defaultExpiry(summary?.expiries ?? [], marketTime(live, symbol, summary?.as_of))
        const at = Math.max(0, ids.indexOf(current ?? ""))
        const step = ids[Math.min(ids.length - 1, Math.max(0, at + (event.key === "ArrowRight" ? 1 : -1)))]
        if (step) navigate({ expiry: step })
        event.preventDefault()
      }
    }
    window.addEventListener("keydown", onKey)
    return () => window.removeEventListener("keydown", onKey)
  }, [navigate, queryClient, route.expiry, view, symbol, pages, live])

  // A server that requires a token refuses everything without it: say so, not that it is still connecting.
  const waiting = live.access === "token-refused" ? "openportd refused the saved token. Enter the token it was started with."
    : live.access === "token-required" ? "openportd answers only with its token. Enter the token it was started with."
    : live.status?.feed.message || "Connecting to openportd…"
  const content = view === "chart" && symbol ? <ChartView symbol={symbol} expiry={route.expiry} />
    : view === "dashboard" ? <DashboardView />
    : view === "brief" ? <BriefView symbol={symbol} />
    : view === "positions" ? <PositionsView />
    : view === "orders" ? <OrdersView />
    : view === "backtest" ? <BacktestView />
    : view === "playbooks" ? <PlaybooksView />
    : view === "journal" ? <JournalView />
    : view === "rules" ? <RulesView />
    : view === "payouts" ? <PayoutsView />
    : view === "engine" ? <EngineView />
    : view === "analysis" ? <AnalysisView />
    : view === "replay" ? <ReplayView onNavigate={(next) => navigate({ view: next })} />
    : !symbol ? (
      <Empty>
        <div className="text-center">
          <div>{live.access ? "This server needs its write token" : "Waiting for the first snapshot…"}</div>
          {!live.status && <div className="mt-3"><WriteAccess /></div>}
          <div className="mt-1 text-xs text-faint">{waiting}</div>
        </div>
      </Empty>
    ) : <TradeView symbol={symbol} view={view} expiry={route.expiry} onNavigate={navigate} />

  return (
    <div className="flex min-h-full">
      <Sidebar view={view} onView={(next) => navigate({ view: next })} open={menu} onClose={closeMenu} />
      <div className="flex min-w-0 flex-1 flex-col">
        <ReplayBanner />
        <DemoPrompt onNavigate={(next) => navigate({ view: next })} />
        <Header symbol={symbol} onSymbol={(s) => navigate({ symbol: s, expiry: null })} onMenu={() => setMenu(true)} menuOpen={menu} />
        <CircuitBreakerBanner />
        <AccountStorageBanner damaged={storage?.damaged} journal={storage?.journal_size} reason={live.trading?.reason} />
        <UpdateNotice />
        <WatchOnlyNotice trading={live.trading} sandboxes={live.status?.sandboxes} onCreated={(id) => {
          live.switchSource("live", "user")
          live.switchAccount(id, "user")
          void queryClient.invalidateQueries()
        }} />
        <main className="min-w-0 flex-1 p-3 lg:p-5">
          <div className="mb-3 flex flex-wrap items-center gap-2">
            <button className="trade-button" onClick={() => setSearch(true)}>Symbol ⌘/Ctrl K</button>
            <button className="trade-button" aria-label="Keyboard shortcuts" onClick={() => setHelp(true)}>?</button>
            <Workspaces route={{ ...route, symbol, view }} />
            {["chain", "positions", "orders", "chart"].includes(view) && <Popout route={{ ...route, symbol, view }} label={view} />}
            {live.trading && (view === "positions" || view === "orders") && <button className="trade-button hidden 2xl:inline" aria-pressed={split} onClick={() => setSplit(!split)}>Positions + orders</button>}
          </div>
          <Watchlist onSymbol={(s) => navigate({ symbol: s, expiry: null })} />
          <div className={split && (view === "positions" || view === "orders") ? "grid min-w-0 gap-4 2xl:grid-cols-2" : ""}>
            {/* A page that fails to render stays a message in its place: the sidebar, header and kill switch keep working. */}
            <div className="min-w-0">
              {titles === 0 && <h1 className="sr-only">{viewLabels[view]}</h1>}
              <PageTitles value={claimTitle}><ErrorBoundary label={viewLabels[view]} resetKey={`${view}:${symbol ?? ""}`}>{content}</ErrorBoundary></PageTitles>
            </div>
            {split && (view === "positions" || view === "orders") && <div className="hidden min-w-0 2xl:block">
              <PageTitles value={null}><ErrorBoundary label={view === "positions" ? viewLabels.orders : viewLabels.positions} resetKey={view}>{view === "positions" ? <OrdersView /> : <PositionsView />}</ErrorBoundary></PageTitles>
            </div>}
          </div>
        </main>
        {help && <HotkeyHelp onClose={() => setHelp(false)} />}
        {search && <SymbolSearch onSymbol={(s) => navigate({ symbol: s, expiry: null })} onClose={() => setSearch(false)} />}
        <AlertWatcher />
        <Toasts />
        <Welcome onNavigate={(next) => navigate({ view: next })} />
        <footer className="border-t border-border px-4 py-2 text-[11px] text-faint">
          OpenPort · open-source options analytics and a paper-trading simulator on your own market data · simulated fills, no order routing · not investment advice ·{" "}
          <a className="underline decoration-dotted hover:text-muted" href="https://github.com/armanruzgar/openport">
            source
          </a>{" "}·{" "}
          <button type="button" className="underline decoration-dotted hover:text-muted" onClick={() => welcome.show()}>
            welcome
          </button>
        </footer>
      </div>
    </div>
  )
}
