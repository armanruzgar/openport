import type { QueryClient } from "@tanstack/react-query"
import type { Tick } from "./types"
import { writeToken } from "../lib/write-token"

export type Connection = "connecting" | "open" | "closed"

/** A socket this long without a message is taken for dead: closed, then opened again. */
const silenceLimit = 10_000

/** Subscribe once per provider; return cleanup for unmount and StrictMode. */
export function connectLive(
  url: string,
  queryClient: QueryClient,
  onTick: (tick: Tick | null) => void,
  onConnection: (connection: Connection) => void,
  onReplayTick: (tick: Tick | null) => void = () => {},
) {
  let socket: WebSocket | null = null
  let retry = 0
  let timer: ReturnType<typeof setTimeout> | undefined
  let disposed = false
  let replayState: string | undefined
  // When this socket last said anything, and when the watchdog last ran.
  let seen = Date.now()
  let checked = seen
  const page = typeof document === "undefined" ? null : document
  const restart = () => { seen = checked = Date.now() }
  page?.addEventListener("visibilitychange", restart)
  // The server ticks every second, also while a replay is paused or steps, so a silent
  // socket is dead even when the browser still calls it open (a sleeping laptop, a changed
  // network). A hidden tab, or one whose timers were held back, is not judged on that gap.
  const watchdog = setInterval(() => {
    const now = Date.now()
    if (page?.visibilityState === "hidden" || now - checked > 2_000) seen = now
    checked = now
    if (!socket || now - seen < silenceLimit) return
    const silent = socket
    lost(silent)
    silent.close()
  }, 1_000)
  // Until this connection first opens or fails, the cache holds only what the page has
  // just asked for (LiveProvider invalidates everything on mount and on a new token).
  let fresh = true

  // Once per socket: a close event after the watchdog gave it up changes nothing.
  const lost = (gone: WebSocket) => {
    if (disposed || socket !== gone) return
    socket = null
    fresh = false
    onTick(null)
    onReplayTick(null)
    onConnection("closed")
    void queryClient.invalidateQueries({ queryKey: ["status"] })
    timer = setTimeout(connect, Math.min(10_000, 500 * 2 ** retry++))
  }
  const connect = () => {
    const token = writeToken.get()
    const protocols = token ? ["openport", `openport.token.${Array.from(new TextEncoder().encode(token), (byte) => byte.toString(16).padStart(2, "0")).join("")}`] : undefined
    const current = protocols ? new WebSocket(url, protocols) : new WebSocket(url)
    socket = current
    restart()
    current.onopen = () => {
      if (disposed || socket !== current) return
      retry = 0
      restart()
      onTick(null)
      onConnection("open")
      // The first open comes moments after the page's own first requests: cancelling
      // and sending them again would only repeat them.
      if (fresh) { fresh = false; return }
      // A restarted server may reuse old version numbers. Invalidate every key,
      // including inactive ones, and cancel responses from the previous session.
      void queryClient.cancelQueries().then(() => {
        if (!disposed && socket === current) return queryClient.invalidateQueries()
      })
    }
    current.onmessage = (event: MessageEvent<string>) => {
      if (disposed || socket !== current) return
      seen = Date.now()
      const message = JSON.parse(event.data) as Tick
      if (message.type === "tick") onTick(message)
      else if (message.type === "replay_tick") {
        onReplayTick(message)
        // The switcher and Replay page share this listing. Refresh on each run's
        // start/finish, even when the page is not mounted, rather than every quote.
        if (message.replay) {
          const next = `${message.replay.id ?? message.replay.started}:${message.replay.finished}`
          if (next !== replayState) {
            replayState = next
            void queryClient.invalidateQueries({ queryKey: ["replay-listing"] })
          }
        }
      }
    }
    current.onclose = () => lost(current)
  }
  connect()
  return () => {
    disposed = true
    clearTimeout(timer)
    clearInterval(watchdog)
    page?.removeEventListener("visibilitychange", restart)
    socket?.close()
  }
}
