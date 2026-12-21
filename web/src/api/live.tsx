import type { DestinationChangeReason } from "../lib/destination-change"
import { watchReplay } from "./replay-watch"
import { announceDestination, subscribeDestinationNotices, captureDestination, destinationLabel, rememberAccounts, rememberReplay } from "./destination"
import { DestinationConfirmation } from "./action-client"
import { useQuery, useQueryClient } from "@tanstack/react-query"
import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState, type ReactNode } from "react"
import { api, tokenRefused } from "./client"
import { connectLive, type Connection } from "./connection"
import { activeAccount, MAIN_ACCOUNT, useActiveAccount } from "../lib/active-account"
import { isSandboxToken, useWriteToken, writeToken } from "../lib/write-token"
import { dataSource, useDataSource, type DataSource } from "../lib/data-source"
import { timeOf } from "../lib/format"
import type { AccountBrief, ReplayState, Status, Tick, UnderlyingSnapshot, UnderlyingStatus } from "./types"

export type { Connection } from "./connection"

/** The socket to openportd is down: since when (wall clock), and whether REST still answers. */
export interface Offline { since: number; reachable: boolean }

interface Live {
  /** The active account's trading status. */
  trading: Status["trading"]
  accountScope: number
  /** Every paper account, and the one the terminal acts on. */
  accounts: AccountBrief[]
  account: string
  switchAccount: (id: string, reason: DestinationChangeReason) => void
  /** Whether the terminal shows the live feed or the replay running beside it, and that replay. */
  source: DataSource
  replay: ReplayState | null
  switchSource: (source: DataSource, reason: DestinationChangeReason) => void
  /**
   * Sends `stop` (the request that stops the running replay), then forgets that run:
   * the server sends no tick once a run is gone, so nothing else would.
   */
  stopReplay: (stop: () => Promise<unknown>) => Promise<void>
  status: Status | undefined
  tick: Tick | null
  connection: Connection
  /** Null while connected; prices, positions and orders on screen stop updating while set. */
  offline: Offline | null
  /**
   * Set when openportd refuses this terminal for want of its token (--require-token):
   * none is saved, or the saved one was refused. Nothing loads until it changes.
   */
  access: "token-required" | "token-refused" | null
  market: Status["market"]
  circuitBreaker: Status["circuit_breaker"]
  underlyings: (UnderlyingSnapshot & Partial<Pick<UnderlyingStatus, "expiries" | "options">>)[]
  /** Version of an underlying's data: queries include it in their key and refetch when it moves. */
  version: (symbol: string) => number
}

const LiveContext = createContext<Live | null>(null)

export function liveState(status: Status | undefined, tick: Tick | null, connection: Connection, accountScope = 0,
  account = MAIN_ACCOUNT, switchAccount: (id: string, reason: DestinationChangeReason) => void = () => {},
  source: DataSource = "live", replay: ReplayState | null = null, switchSource: (source: DataSource, reason: DestinationChangeReason) => void = () => {},
  stopReplay: (stop: () => Promise<unknown>) => Promise<void> = async (stop) => { await stop() }, offline: Offline | null = null,
  access: Live["access"] = null, held: Tick | null = null): Live {
  const connectedTick = connection === "open" ? tick : null
  // Between sockets the last tick stands until REST answers with something newer, so the
  // versions that key every query do not fall back to an older status poll's.
  const latest = connectedTick ?? held
  const accounts = latest?.accounts ?? status?.accounts ?? []
  const main = latest?.trading === undefined ? status?.trading : latest.trading
  // Another account's status comes from the account list; older servers have only the main one.
  const trading = account === MAIN_ACCOUNT ? main : accounts.find((a) => a.id === account)?.trading
  const replayReason = source === "replay" && (replay?.fast_forwarding ? "REPLAY_FAST_FORWARD" : replay?.stepping ? "REPLAY_STEPPING"
    : replay?.finished ? "REPLAY_READ_ONLY" : null)
  const availableTrading = replayReason && trading ? { ...trading, write: "disabled" as const, reason: replayReason } : trading
  return {
    // REST capability is required: old servers must never expose trading UI.
    trading: status?.trading ? availableTrading : undefined,
    accountScope,
    accounts,
    account,
    switchAccount,
    source,
    replay,
    switchSource,
    stopReplay,
    status,
    tick: connectedTick,
    connection,
    offline: connection === "open" ? null : offline,
    access,
    market: latest?.market === undefined ? status?.market : latest.market,
    circuitBreaker: latest?.circuit_breaker === undefined ? status?.circuit_breaker : latest.circuit_breaker,
    underlyings: latest
      ? latest.underlyings.map((u) => ({ ...status?.underlyings.find((previous) => previous.symbol === u.symbol), ...u }))
      : status?.underlyings ?? [],
    version: (symbol) => latest?.underlyings.find((u) => u.symbol === symbol)?.version
      ?? status?.underlyings.find((u) => u.symbol === symbol)?.version ?? 0,
  }
}

/// Keeps one WebSocket to openportd open (reconnecting with backoff) and exposes the
/// latest connected tick. REST status polls more often while the socket is down.
export function LiveProvider({ children }: { children: ReactNode }) {
  const queryClient = useQueryClient()
  const token = useWriteToken()
  const sandbox = isSandboxToken(token) ? writeToken.sandboxAccount() : ""
  const [tick, setTick] = useState<Tick | null>(null)
  const [replayTick, setReplayTick] = useState<Tick | null>(null)
  // The last tick of each source and when it came, for `held` below.
  const last = useRef<Partial<Record<DataSource, { tick: Tick; at: number }>>>({})
  const [reconnecting, setReconnecting] = useState(false)
  const [returnReplay, setReturnReplay] = useState(false)
  const [notice, setNotice] = useState<string | null>(null)
  const replaySeen = useRef(Date.now())
  const replayRun = useRef<string | undefined>(undefined)
  // The trader's own Stop is being answered: the run is ending here, not in another window.
  const stopping = useRef(false)
  const [connection, setConnection] = useState<Connection>("connecting")
  // When the socket last went down; the first attempt failing counts too.
  const [lostAt, setLostAt] = useState<number | null>(null)
  useEffect(() => {
    if (connection === "open") setLostAt(null)
    else if (connection === "closed") setLostAt((since) => since ?? Date.now())
  }, [connection])
  const [accountScope, setAccountScope] = useState(0)
  const account = useActiveAccount()
  const source = useDataSource()
  const status = useQuery({
    queryKey: ["status", source, sandbox || (token ? "authenticated" : "public")],
    queryFn: ({ signal }) => api.status(signal),
    // Refused for want of the token, polling would only be refused again: a new token asks anew.
    refetchInterval: (query) => tokenRefused(query.state.error) ? false : connection === "open" ? 10_000 : 2_000,
  })
  const refused = tokenRefused(status.error)
  const access: Live["access"] = refused ? token ? "token-refused" : "token-required" : null

  useEffect(() => {
    // The socket is refused too until the token changes; this runs again when it does.
    // Nothing on screen is live meanwhile, so the last tick is dropped with the socket.
    last.current = {}
    if (refused) { setTick(null); setReplayTick(null); setConnection("closed"); return }
    const scheme = window.location.protocol === "https:" ? "wss" : "ws"
    setTick(null)
    setReplayTick(null)
    // A reconnect keeps the account scope: the destination is unchanged, so an order sent
    // before a blip still shows its result. Opening the socket refetches every query instead.
    return connectLive(`${scheme}://${window.location.host}/ws`, queryClient, (next) => {
      if (next) last.current.live = { tick: next, at: Date.now() }
      setTick(next)
    }, setConnection, (next) => {
      if (next) { last.current.replay = { tick: next, at: Date.now() }; replaySeen.current = Date.now(); setReconnecting(false); rememberReplay(next.replay?.id) }
      setReplayTick(next)
    })
  }, [queryClient, token, refused])

  useEffect(() => subscribeDestinationNotices(setNotice), [])

  useEffect(() => { void queryClient.invalidateQueries() }, [queryClient, token])

  const history = useQuery({ enabled: !isSandboxToken(token), queryKey: ["replay-listing"], queryFn: ({ signal }) => api.replay(signal), refetchInterval: 10_000 })
  const archived = source.startsWith("history:") ? history.data?.history?.find((run) => run.id === source.slice(8)) : undefined

  // REST answering while the socket is down still takes orders; a status poll failing
  // since the socket went down means the server cannot be reached at all.
  const reachable = !(status.isError && status.errorUpdatedAt >= Math.max(status.dataUpdatedAt, lostAt ?? 0))
  const offline = useMemo(() => lostAt == null ? null : { since: lostAt, reachable }, [lostAt, reachable])
  // A new account is a new scope: account-bound views remount and refetch.
  const switchAccount = useCallback((id: string, reason: DestinationChangeReason) => {
    activeAccount.set(id, reason)
    setAccountScope((scope) => scope + 1)
  }, [])
  // Everything cached came from the other source: drop it, and remount account views.
  const switchSource = useCallback((next: DataSource, reason: DestinationChangeReason) => {
    if (dataSource.get() === next) return
    dataSource.set(next, reason)
    queryClient.removeQueries()
    setAccountScope((scope) => scope + 1)
  }, [queryClient])
  // A new run reuses /api/replay but has a different account, including when
  // another browser started it. Do not reuse the previous run's cached trades, nor
  // its market data: the new engine's versions restart, so version-keyed entries match.
  useEffect(() => {
    const id = replayTick?.replay?.id
    if (id && replayRun.current && id !== replayRun.current && source === "replay") {
      queryClient.removeQueries({ queryKey: ["trading"] })
      void queryClient.resetQueries({ predicate: ({ queryKey }) => !["status", "replay-listing"].includes(String(queryKey[0])) })
      void queryClient.invalidateQueries({ queryKey: ["status", "replay"] })
      setAccountScope((scope) => scope + 1)
    }
    replayRun.current = id
  }, [replayTick?.replay?.id, source, queryClient])
  // A replay that stopped, here or in another window, returns the terminal to the live feed.
  useEffect(() => {
    if (source !== "replay") return
    replaySeen.current = Date.now()
    return watchReplay({ now: Date.now, seen: () => replaySeen.current, probe: async signal => {
        const listing = await api.replay(signal)
        setReturnReplay(!!listing.replay)
        queryClient.setQueryData(["replay-listing"], listing)
        return listing
      },
      reconnecting: setReconnecting, leave: reason => {
        if (stopping.current) return
        delete last.current.replay
        setReplayTick(null)
        switchSource("live", "automatic")
        setNotice(`${reason} Orders now go to ${destinationLabel(captureDestination())}.`)
      } })
  }, [source, switchSource, queryClient])
  const stopReplay = useCallback(async (stop: () => Promise<unknown>) => {
    stopping.current = true
    try { await stop() } finally { stopping.current = false }
    // No tick says a run stopped: forget its last one, so no page keeps showing it as
    // running, and leave it if it was being traded.
    delete last.current.replay
    setReplayTick(null)
    setReturnReplay(false)
    void queryClient.invalidateQueries({ queryKey: ["replay-listing"] })
    if (dataSource.get() !== "replay") return
    switchSource("live", "user")
    setNotice(`The replay stopped. Orders now go to ${destinationLabel(captureDestination())}.`)
  }, [queryClient, switchSource])
  // A run stopped in another window ends the same way. Once the listing no longer has it
  // and its ticks have stopped, forget it, so the Replay page stops offering to trade it.
  const listed = history.data
  useEffect(() => {
    const id = replayTick?.replay?.id
    if (!id || !listed || listed.replay?.id === id || Date.now() - replaySeen.current < 3_000) return
    delete last.current.replay
    setReplayTick(null)
  }, [listed, replayTick])
  // Fall back to the main account when the active one is gone (or the server keeps only one).
  const known = useMemo(() => tick?.accounts ?? (source === "live" ? status.data?.accounts ?? (status.data ? [] : undefined) : undefined),
    [tick, source, status.data])
  // Judge an account only against a list that arrived after switching to it: a just-created
  // account is missing from the tick that was current when it was created.
  const judged = useRef({ account, known })
  useEffect(() => {
    if (judged.current.account !== account) { judged.current = { account, known }; return }
    if (judged.current.known === known) return
    judged.current.known = known
    if (!isSandboxToken(token) && source === "live" && known && account !== MAIN_ACCOUNT && !known.some((a) => a.id === account)) {
      switchAccount(MAIN_ACCOUNT, "automatic")
      announceDestination("The active account is no longer available.")
    }
  }, [source, known, account, switchAccount, token])
  useEffect(() => {
    if (!sandbox) return
    if (source !== "live") switchSource("live", "automatic")
    if (sandbox !== account) switchAccount(sandbox, "automatic")
    if (source === "live" && status.data && !status.isFetching && !status.data.sandboxes?.enabled) {
      activeAccount.set(MAIN_ACCOUNT, "automatic")
      writeToken.set("")
      announceDestination("Sandbox access ended.")
    }
  }, [sandbox, status.data, status.isFetching, account, switchAccount, source, switchSource])
  useEffect(() => {
    rememberAccounts(known ?? [])
    if (history.data) setReturnReplay(!!history.data.replay)
  }, [known, history.data])
  useEffect(() => {
    let previous = captureDestination()
    const changed = (reason: DestinationChangeReason) => {
      const next = captureDestination()
      if (next.source !== previous.source || next.account !== previous.account) {
        // Every new destination is a new account scope, however it was set: a sandbox
        // that expires or ends sets the account directly. Account views remount, and the
        // old account's cached data and late responses are no longer taken for this one's.
        setAccountScope((scope) => scope + 1)
        if (reason === "automatic") setNotice(`Destination changed from ${destinationLabel(previous)}. Orders now go to ${destinationLabel(next)}.`)
        previous = next
      }
    }
    const accountSubscription = activeAccount.subscribe(changed)
    const sourceSubscription = dataSource.subscribe(changed)
    return () => { accountSubscription(); sourceSubscription() }
  }, [])
  const held = last.current[source]
  const value = useMemo<Live>(
    () => liveState(status.data, source === "replay" ? replayTick : source === "live" ? tick : null, connection, accountScope,
      source !== "live" ? MAIN_ACCOUNT : account, switchAccount, source, source.startsWith("history:") ? archived ?? null : replayTick?.replay ?? null, switchSource, stopReplay, offline, access,
      held && held.at > status.dataUpdatedAt ? held.tick : null),
    [status.data, status.dataUpdatedAt, held, tick, replayTick, connection, accountScope, account, switchAccount, source, switchSource, archived, stopReplay, offline, access],
  )
  return <LiveContext value={value}>
    {access ? <TokenRefused access={access} /> : value.offline && <ConnectionLost offline={value.offline} />}
    {reconnecting && source === "replay" && <div role="status" className="border-b border-warn/40 bg-warn/10 px-4 py-2 text-xs">Reconnecting to the replay…</div>}
    {notice && <div role="alert" className="border-b border-warn/40 bg-warn/10 px-4 py-2 text-xs">
      {notice}
      {source !== "replay" && (history.data ? !!history.data.replay : returnReplay) && <button className="trade-button ml-3" onClick={() => switchSource("replay", "user")}>Back to replay</button>}
      <button className="trade-button ml-3" onClick={() => setNotice(null)}>OK</button>
    </div>}
    {children}<DestinationConfirmation />
  </LiveContext>
}

/** Says, above every page, that the server is up but answers only with its token. */
function TokenRefused({ access }: { access: NonNullable<Live["access"]> }) {
  return <div role="alert" className="border-b border-danger/40 bg-danger/10 px-4 py-2 text-xs">
    {access === "token-refused"
      ? "openportd refused the saved token, so nothing here loads or updates. Enter the token it was started with."
      : "openportd answers only with its token, and this browser has none saved. Enter the token it was started with."}
  </div>
}

const lostClock = new Intl.DateTimeFormat(undefined, { hour: "2-digit", minute: "2-digit", second: "2-digit" })
/** Says, above every page, that what is on screen stopped updating, and whether orders can still be sent. */
function ConnectionLost({ offline }: { offline: Offline }) {
  const at = lostClock.format(offline.since)
  return <div role="alert" className="border-b border-danger/40 bg-danger/10 px-4 py-2 text-xs">
    {offline.reachable
      ? `The live connection to openportd dropped at ${at}. Prices and positions update only every few seconds; reconnecting…`
      : `Lost the connection to openportd at ${at}. Prices, positions and orders on screen are frozen as of then, and orders cannot be sent; reconnecting…`}
  </div>
}

/**
 * The replay whose account the terminal shows: the one it trades, or an archived
 * run. Null on the live source, where `replay` is a run playing beside it, which
 * has nothing to do with the live accounts' trades.
 */
export function shownReplay(live: Pick<Live, "source" | "replay">): ReplayState | null {
  return live.source === "live" ? null : live.replay
}

/** Replay and simulated feeds use market time; live providers use the wall clock. */
export function marketNow(live: Pick<Live, "source" | "replay" | "status" | "underlyings">): number {
  const replay = live.source !== "live" ? timeOf(live.replay?.time) : Number.NaN
  if (Number.isFinite(replay)) return replay
  if (live.status?.provider.simulated) {
    const times = live.underlyings.map(underlying => timeOf(underlying.as_of)).filter(Number.isFinite)
    if (times.length) return Math.max(...times)
  }
  return Date.now()
}

/** Latest effective market time for a chain, including delayed feeds and paused replays. */
export function marketTime(live: Pick<Live, "underlyings">, symbol: string, asOf?: string | null): number {
  return timeOf(live.underlyings.find((u) => u.symbol === symbol)?.as_of ?? asOf)
}

export function useLive(): Live {
  const live = useContext(LiveContext)
  if (!live) throw new Error("useLive outside LiveProvider")
  return live
}
