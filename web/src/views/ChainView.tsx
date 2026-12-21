import { shortcutAllowed } from "../lib/keyboard"
import { useQueries } from "@tanstack/react-query"
import { useEffect, useMemo, useState } from "react"
import { api } from "../api/client"
import { useHeldChains, useHeldQuery } from "../api/held"
import { planEntryNotice, planMarketTime } from "../lib/plan-rules"
import { marketTime, useLive } from "../api/live"
import type { ChainRow, OptionQuote } from "../api/types"
import { ExpiryPicker } from "../components/ExpiryPicker"
import { ChainTable } from "../components/ChainTable"
import { useChainPrefs } from "../lib/chain-prefs"
import { NotUpdating } from "../components/NotUpdating"
import { CoverageBadge, Empty, Panel, Segmented, Stat } from "../components/ui"
import { expiryCoverage } from "../lib/coverage"
import { count, days, fixed, isNum, money, pct, price, vol } from "../lib/format"
import { matchingPayload } from "../lib/payload"
import { marketDataError } from "../lib/errors"
import { americanApproximation, rateSourceHint } from "../lib/model"
import { OrderTicket, type TicketSelection } from "../components/OrderTicket"
import { PriceChart } from "../components/PriceChart"
import { StrategyTicket } from "../components/StrategyTicket"
import { StrategyTemplates } from "../components/StrategyTemplates"
import { TradeSharesDialog } from "../components/StockActions"
import { CoveredStrategyDialog } from "../components/CoveredStrategyDialog"
import { deliversShares } from "../lib/trading"
import { MAX_LEGS, strategyLabel, toggleLeg, type StrategyLeg, type TemplateSetup } from "../lib/strategy"
import { Dialog } from "../components/Dialog"
import { useAccount, usePortfolio } from "../api/trading"
import { useMediaQuery } from "../lib/media"
import { sideFromCell } from "../lib/trading"
import { autoCloseCountdown, defaultExpiry } from "../lib/expiry"

const windows = [
  { value: 0.02, label: "±2%" },
  { value: 0.05, label: "±5%" },
  { value: 0.1, label: "±10%" },
  { value: 0, label: "All" },
]

/// Median distance, in vol points, between our IVs and the provider's on the
/// out-of-the-money side (the one both sides of the smile come from).
function vendorAgreement(rows: ChainRow[], forward: number | null) {
  if (!isNum(forward)) return null
  const diffs: number[] = []
  for (const row of rows) {
    const side = row.strike >= forward ? row.call : row.put
    if (side && isNum(side.iv) && isNum(side.vendor_iv)) diffs.push(Math.abs(side.iv - side.vendor_iv) * 100)
  }
  if (diffs.length === 0) return null
  diffs.sort((a, b) => a - b)
  return { median: diffs[Math.floor(diffs.length / 2)] ?? 0, count: diffs.length }
}

export function ChainView({ symbol, expiry, onExpiry }: { symbol: string; expiry: string | null; onExpiry: (id: string) => void }) {
  const live = useLive()
  const account = useAccount().data
  const planNotice = planEntryNotice(account?.rules, symbol, planMarketTime(account?.time,
    live.underlyings.find((u) => u.symbol === symbol)?.as_of, live.source !== "live" ? live.replay?.time : null), false, account)
  const version = live.version(symbol)
  const [prefs, updatePrefs] = useChainPrefs(symbol)
  const { window, greeks: showGreeks, liquidity: showLiquidity, mode } = prefs
  const setWindow = (window: number) => updatePrefs({ window })
  const [ticket, setTicket] = useState<TicketSelection | null>(null)
  // Strategy mode collects up to four legs from the chain for one multi-leg order.

  const [legs, setLegs] = useState<StrategyLeg[]>([])
  const [templatesOpen, setTemplatesOpen] = useState(false)
  const [sharesOpen, setSharesOpen] = useState(false)
  const [stockStrategy, setStockStrategy] = useState<"covered-call" | "collar" | null>(null)
  const [template, setTemplate] = useState<TemplateSetup>()
  const editLegs = (next: StrategyLeg[]) => { setLegs(next); setTemplate(undefined) }
  // Narrow screens collect legs in a bar and open the ticket only to review, so the chain stays usable.
  const [reviewing, setReviewing] = useState(false)
  const [untradable, setUntradable] = useState<string | null>(null)
  // Wide screens dock the ticket beside the chain so quotes stay visible.
  const docked = useMediaQuery("(min-width: 1280px)")
  const portfolio = usePortfolio().data
  const positions = portfolio?.positions
  const held = useMemo(() => new Map((positions ?? []).map((p) => [p.symbol, p.quantity])), [positions])
  const usedList = portfolio?.liquidity_used
  const used = useMemo(() => new Map((usedList ?? []).map((u) => [u.symbol, u])), [usedList])

  const summary = useHeldQuery({
    queryKey: ["summary", symbol, version],
    queryFn: ({ signal }) => api.summary(symbol, signal),
    placeholderData: (previous) => matchingPayload(previous, symbol),
  }, ["summary", symbol])
  const summaryData = matchingPayload(summary.data, symbol)
  const expiries = summaryData?.expiries ?? []
  const now = marketTime(live, symbol, summaryData?.as_of)
  const selected = expiry && expiries.some((e) => e.id === expiry) ? expiry : defaultExpiry(expiries, now)
  useEffect(() => { setTicket(null); setUntradable(null); setTemplatesOpen(false); setSharesOpen(false); setStockStrategy(null) }, [symbol, selected, live.accountScope])
  // A strategy keeps its legs across expiries, for calendars and diagonals.
  useEffect(() => { setLegs([]); setTemplate(undefined); setReviewing(false) }, [symbol, live.accountScope])
  // The saved mode can also change from another tab or a restored workspace, so clear here, not in the toggle.
  useEffect(() => { setTicket(null); setLegs([]); setTemplate(undefined); setTemplatesOpen(false); setReviewing(false) }, [mode])

  const chain = useHeldQuery({
    queryKey: ["chain", symbol, selected, window, version],
    queryFn: ({ signal }) => api.chain(symbol, selected as string, window, signal),
    enabled: selected != null,
    placeholderData: (previous) => matchingPayload(previous, symbol, selected),
  }, ["chain", symbol, selected, window])

  const data = matchingPayload(chain.data, symbol, selected)
  const forward = data?.expiry.forward ?? null
  const atmStrike = useMemo(() => {
    if (!data || !isNum(forward)) return null
    let best: number | null = null
    for (const row of data.strikes) if (best == null || Math.abs(row.strike - forward) < Math.abs(best - forward)) best = row.strike
    return best
  }, [data, forward])
  const agreement = useMemo(() => (data ? vendorAgreement(data.strikes, forward) : null), [data, forward])
  // Legs follow the chain's latest quotes, fetching the chains of legs in other expiries, and
  // the selected expiry's whole chain once a leg or the ticket is outside the strike window.
  const [expanded, setExpanded] = useState<Set<string>>(new Set())
  useEffect(() => setExpanded(new Set()), [symbol])
  const outside = data != null && [...legs.filter((leg) => leg.expiry === selected).map((leg) => leg.strike),
    ...(ticket && ticket.expiry.id === selected ? [ticket.strike] : [])].some((strike) => !data.strikes.some((row) => row.strike === strike))
  const otherExpiries = [...new Set([...legs.map((leg) => leg.expiry), ...(prefs.stacked ? [...expanded].filter((id) => expiries.some((e) => e.id === id)) : []),
    ...(outside && selected ? [selected] : [])])].filter((id) => id !== selected || outside)
  const others = useQueries({ queries: otherExpiries.map((id) => ({
    queryKey: ["chain", symbol, id, 0, version],
    queryFn: ({ signal }: { signal: AbortSignal }) => api.chain(symbol, id, 0, signal),
  })) })
  const otherChains = useHeldChains(symbol, otherExpiries, others)
  const chains = new Map([...(data && selected ? [[selected, data] as const] : []), ...otherChains])
  const liveLegs = legs.map((leg) => ({ ...leg, quote: chains.get(leg.expiry)?.strikes.find((row) => row.strike === leg.strike)?.[leg.type] ?? leg.quote }))
  const legExpiries = [...chains.values()].map((chain) => chain.expiry).filter((e) => legs.some((leg) => leg.expiry === e.id))
  const smiles = new Map([...chains].map(([id, chain]) => [id, chain.strikes]))
  const highlighted = useMemo(() => new Map<string, "bid" | "ask">(mode === "strategy"
    ? legs.map((leg) => [leg.symbol, leg.side === "buy" ? "ask" : "bid"])
    : ticket ? [[ticket.symbol, ticket.cell]] : []), [mode, legs, ticket])
  const strategyOpen = mode === "strategy" && legs.length > 0
  const provider = live.status?.provider.name ?? "vendor"

  function chooseQuote(source: NonNullable<typeof data>, quote: OptionQuote, row: ChainRow, optionType: "call" | "put", cell: "bid" | "ask") {
    if (!quote.tradable || !quote.symbol) { setUntradable(quote.untradable_reason ?? "Contract unavailable for paper trading"); return }
    if (mode === "strategy") {
      if (legs.length >= MAX_LEGS && !legs.some((leg) => leg.symbol === quote.symbol)) { setUntradable(`A strategy has at most ${MAX_LEGS} legs.`); return }
      setTemplate(undefined)
      setLegs((current) => toggleLeg(current, { symbol: quote.symbol!, underlying: symbol, side: sideFromCell(cell), ratio: 1, type: optionType,
        strike: row.strike, expiry: source.expiry.id, quote }))
      return
    }
    const clickedPrice = quote[cell]
    setTicket({ symbol: quote.symbol, underlying: symbol, expiry: source.expiry, strike: row.strike, optionType, cell,
      price: isNum(clickedPrice) ? String(clickedPrice) : "", spot: source.spot })

  }
  const underlying = live.underlyings.find((u) => u.symbol === symbol)
  const feed = live.status?.feed.state
  if (summary.error && !summaryData) return <Empty>{marketDataError(summary.error, symbol, underlying, feed)}</Empty>
  if (!summaryData) return <Empty>Loading {symbol}…</Empty>

  const e = data?.expiry
  const summaryExpiry = expiries.find((item) => item.id === selected)
  const countdown = autoCloseCountdown(summaryExpiry, now)
  const counts = e?.coverage === undefined ? summaryExpiry?.coverage : e.coverage
  const baseCoverage = expiryCoverage(counts)
  const coverage = baseCoverage && counts?.volume != null ? { ...baseCoverage,
    label: `${baseCoverage.label} · Vol ${count(counts.volume)}/${count(counts.options)}` } : baseCoverage
  const deamericanized = e?.deamericanized ?? summaryExpiry?.deamericanized
  const approximation = americanApproximation(symbol, summaryData.american_approximation, e?.style ?? summaryExpiry?.style, deamericanized)
  return (
    <div className="flex flex-col gap-3">
      {planNotice && <p role="status" className="text-sm text-warn">{planNotice}</p>}
      <NotUpdating error={chain.error && data ? chain.error : summary.error} />
      <ExpiryPicker expiries={expiries} value={selected} onChange={onExpiry} />
      {countdown && <p role="status" className="text-xs tabular text-warn">{countdown}</p>}

      {e && (
        <div className="grid grid-cols-2 gap-2 sm:grid-cols-3 lg:grid-cols-6">
          <Stat label="Forward" value={price(e.forward)} hint="Implied from put-call parity across near-the-money strikes" />
          <Stat
            label="Rate"
            value={`${pct(e.rate, 2)}${e.rate_fitted ? "" : "*"}`}
            hint={rateSourceHint(e)}
          />
          <Stat label="ATM vol" value={vol(e.atm_iv)} hint="Smile interpolated at the forward, in vol points" />
          <Stat label="To expiry" value={days(e.days)} hint={`Settles ${e.settlement === "AM" ? "on the opening print" : "at the close"} on ${e.expiry}`} />
          <Stat label="GEX" value={money(e.gex)} tone={isNum(e.gex) && e.gex < 0 ? "negative" : "positive"} hint="Dealer hedging per 1% move for this expiry (open-interest convention)" />
          <Stat
            label={`vs ${provider} IV`}
            value={agreement ? `${fixed(agreement.median, 3)} vp` : "–"}
            hint={agreement ? `Median gap between OpenPort's IVs and ${provider}'s over ${agreement.count} out-of-the-money options` : `${provider} publishes no IVs`}
          />
        </div>
      )}

      <PriceChart key={symbol} symbol={symbol} spot={data?.spot ?? summaryData.spot} expiry={e ?? null} />

      <div onKeyDown={(event) => { if (event.key === "Escape" && shortcutAllowed(event.nativeEvent)) { setTicket(null); setReviewing(false) } }} className={docked && (ticket || strategyOpen) ? "grid items-start gap-3 xl:grid-cols-[minmax(0,1fr)_24rem]" : ""}>
      <Panel
        title={<>{e ? `${symbol} ${e.expiry} ${e.settlement}` : symbol}{(live.status?.provider.simulated || (live.source === "replay" && live.replay?.demo)) && <span className="text-warn"> · simulated prices and volume</span>}</>}
        actions={
          <>
            <CoverageBadge coverage={coverage} />
            <button type="button" className="trade-button" aria-pressed={prefs.stacked} onClick={() => updatePrefs({ stacked: !prefs.stacked })}>Stack expiries</button>
            {live.trading && deliversShares(symbol) && <button type="button" className="trade-button" onClick={() => setSharesOpen(true)}>Trade shares</button>}
            {live.trading && <Segmented label="Ticket mode" value={mode} onChange={(next) => updatePrefs({ mode: next })}
              options={[{ value: "single", label: "Single" }, { value: "strategy", label: "Strategy" }]} />}
            {live.trading && mode === "strategy" && <button type="button" className="trade-button" disabled={!data} onClick={() => setTemplatesOpen(true)}>Templates</button>}
            <Segmented label="Strike window" value={window} options={windows} onChange={setWindow} />
            <button type="button" className="trade-button" aria-pressed={showLiquidity} onClick={() => updatePrefs({ liquidity: !showLiquidity })}>Liquidity columns</button>
            <Segmented
              label="Columns"
              value={showGreeks ? "greeks" : "quotes"}
              options={[
                { value: "quotes", label: "Quotes" },
                { value: "greeks", label: "Greeks" },
              ]}
              onChange={(v) => updatePrefs({ greeks: v === "greeks" })}
            />
          </>
        }
      >
        {data ? (
          <ChainTable key={`${symbol}/${selected}`} rows={data.strikes} forward={forward} atmStrike={atmStrike} showGreeks={showGreeks} showLiquidity={showLiquidity} provider={provider}
            selected={highlighted} held={held} used={used}
            onQuote={live.trading ? (quote, row, optionType, cell) => chooseQuote(data, quote, row, optionType, cell) : undefined} />
        ) : (
          <Empty>{chain.error ? marketDataError(chain.error, symbol, underlying, feed) : "Loading chain…"}</Empty>
        )}
        {prefs.stacked && expiries.filter((expiry) => expiry.id !== selected).map((expiry) => {
          const source = chains.get(expiry.id)
          const open = expanded.has(expiry.id)
          return <section key={expiry.id} className="mt-3 border-t border-border pt-2">
            <button type="button" className="trade-button mb-2" aria-expanded={open} onClick={() => setExpanded((current) => {
              const next = new Set(current); if (open) next.delete(expiry.id); else next.add(expiry.id); return next
            })}>{open ? "▾" : "▸"} {expiry.id}</button>
            {open && (source ? <ChainTable rows={source.strikes.filter((row) => !window || !isNum(source.spot) || Math.abs(row.strike / source.spot - 1) <= window)}
              forward={source.expiry.forward} atmStrike={null} showGreeks={showGreeks} showLiquidity={showLiquidity} provider={provider}
              selected={highlighted} held={held} used={used} onQuote={live.trading ? (quote, row, type, cell) => chooseQuote(source, quote, row, type, cell) : undefined} />
              : <p className="text-xs text-muted">{others[otherExpiries.indexOf(expiry.id)]?.isError ? "Could not load this expiry." : "Loading expiry…"}</p>)}
          </section>
        })}
        {deamericanized && (
          <p className="mt-2 text-[11px] text-muted">
            IVs de-Americanised: early-exercise premium removed with a Leisen-Reimer tree
          </p>
        )}
        {approximation && (
          <p className="mt-2 text-[11px] text-muted">
            IVs and Greeks use a European model, accurate for the out-of-the-money side of American-style options.
          </p>
        )}
      </Panel>
      {live.trading && strategyOpen && data && (docked ? <div className="sticky top-16">
        <StrategyTicket smiles={smiles} template={template} legs={liveLegs} onLegs={editLegs} expiries={legExpiries} underlying={symbol} spot={data.spot}
          trading={live.trading} variant="panel" onClose={() => editLegs([])} />
      </div> : reviewing ? <StrategyTicket smiles={smiles} template={template} legs={liveLegs} onLegs={(next) => { editLegs(next); if (!next.length) setReviewing(false) }}
          expiries={legExpiries} underlying={symbol} spot={data.spot} trading={live.trading} variant="dialog" onClose={() => setReviewing(false)} />
      : /* From lg the sidebar (w-60, z-40) covers the viewport's left 15rem: the bar starts beside it. */
        <div role="region" aria-label="Strategy legs" className="fixed inset-x-3 bottom-3 z-20 flex items-center justify-between gap-3 rounded-lg border border-accent/50 bg-panel p-3 shadow-chart lg:left-[calc(15rem_+_0.75rem)]">
          <div className="min-w-0 text-sm">
            <div className="truncate font-medium">{symbol} {strategyLabel(liveLegs)}</div>
            <div className="text-xs text-muted">{legs.length} of {MAX_LEGS} legs{legExpiries.length > 1 ? ` · ${legExpiries.length} expiries` : ""} · {legs.length < 2 ? "tap another bid or ask" : "tap to add or remove"}</div>
          </div>
          <div className="flex shrink-0 gap-2">
            <button type="button" className="trade-button" onClick={() => editLegs([])}>Clear</button>
            <button type="button" className="trade-button border-accent" disabled={legs.length < 2} onClick={() => setReviewing(true)}>Review</button>
          </div>
        </div>)}
      {live.trading && mode === "single" && ticket && ticket.underlying === symbol && chains.has(ticket.expiry.id) && <div className={docked ? "sticky top-16" : ""}>
        <OrderTicket
          key={`${ticket.symbol}/${ticket.cell}`}
          selection={{ ...ticket, spot: chains.get(ticket.expiry.id)?.spot ?? null }} trading={live.trading} variant={docked ? "panel" : "dialog"}
          smile={ticket.expiry.id === selected ? data?.strikes : chains.get(ticket.expiry.id)?.strikes}
          quote={chains.get(ticket.expiry.id)?.strikes.find((row) => row.strike === ticket.strike)?.[ticket.optionType] ?? null}
          onClose={() => setTicket(null)} />
      </div>}
      </div>
      {live.trading && sharesOpen && <TradeSharesDialog key={`${symbol}`} initial={symbol} trading={live.trading} onClose={() => setSharesOpen(false)} />}
      {live.trading && stockStrategy && data && <CoveredStrategyDialog key={`${symbol}/${selected}`} kind={stockStrategy} chain={data} trading={live.trading} onClose={() => setStockStrategy(null)} />}
      {live.trading && templatesOpen && data && <StrategyTemplates key={`${symbol}/${selected}`} near={data} expiries={expiries}
        onStockStrategy={(kind) => { setTemplatesOpen(false); setStockStrategy(kind) }} onClose={() => setTemplatesOpen(false)} onApply={(setup) => { setLegs(setup.legs); setTemplate(setup); setTemplatesOpen(false); setReviewing(true) }} />}
      {live.trading && untradable && <Dialog title="Paper trading unavailable" onClose={() => setUntradable(null)}><p className="text-sm text-warn">{untradable}</p></Dialog>}
    </div>
  )
}
