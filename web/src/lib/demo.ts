import { useSyncExternalStore } from "react"
import type { UnderlyingSnapshot } from "../api/types"
import { joinList } from "./format"

/**
 * No underlying on the live feed takes paper orders now: each market is closed or its
 * feed has stalled. A circuit-breaker halt lasts minutes, so it is not offered the demo.
 */
export function nothingTrades(underlyings: UnderlyingSnapshot[]): boolean {
  if (underlyings.some((u) => u.paper?.reason === "MARKET_HALTED")) return false
  return underlyings.length > 0 && underlyings.every((u) => (u.paper ? !u.paper.accepting : u.session?.open === false))
}

const isClosed = (u: UnderlyingSnapshot) => (u.paper ? u.paper.reason === "SESSION_CLOSED" : u.session?.open === false)
const isStalled = (u: UnderlyingSnapshot) => u.paper?.reason === "FEED_STALLED"
/** A feed that fails and has never sent a price: one still connecting has not failed. */
const isDead = (u: UnderlyingSnapshot) => u.state === "error" && u.paper?.reason === "INVALID_QUOTE"

/** Whether every underlying has a reason not to trade that waiting a moment does not clear. */
export const idleSettled = (underlyings: UnderlyingSnapshot[]) => underlyings.every((u) => isClosed(u) || isStalled(u) || isDead(u))

/** Why nothing trades, in a few words. */
export function idleReason(underlyings: UnderlyingSnapshot[]): string {
  if (!idleSettled(underlyings)) return "Nothing can be traded right now"
  const symbols = (which: (u: UnderlyingSnapshot) => boolean) => underlyings.filter(which).map((u) => u.symbol)
  const stalled = symbols(isStalled), dead = symbols(isDead)
  if (stalled.length === underlyings.length) return "The market data feed has stalled"
  if (dead.length === underlyings.length) return "The market data feed is not answering"
  const reasons = [
    ...(underlyings.some(isClosed) ? ["options markets are closed"] : []),
    ...(stalled.length ? [`the ${stalled.join(", ")} feed has stalled`] : []),
    ...(dead.length ? [`the ${dead.join(", ")} feed is not answering`] : []),
  ]
  return joinList(reasons).replace(/^./, (first) => first.toUpperCase())
}

const key = "openport.demo-prompt"
/** Whether the demo offer is put away: for the rest of the browser session once dismissed. */
export function createPromptStore(storage: () => Pick<Storage, "getItem" | "setItem">) {
  let hidden: boolean | undefined
  const listeners = new Set<() => void>()
  return {
    get() {
      if (hidden === undefined) {
        try { hidden = storage().getItem(key) === "later" } catch { hidden = false }
      }
      return hidden
    },
    hide() {
      hidden = true
      try { storage().setItem(key, "later") } catch { /* Hidden for this page. */ }
      listeners.forEach((listener) => listener())
    },
    subscribe(listener: () => void) { listeners.add(listener); return () => { listeners.delete(listener) } },
  }
}
export const demoPrompt = createPromptStore(() => window.sessionStorage)
export function useDemoPromptHidden() {
  return useSyncExternalStore(demoPrompt.subscribe, demoPrompt.get, demoPrompt.get)
}
