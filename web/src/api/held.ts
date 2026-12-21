import { useQuery, type QueryKey, type UseQueryOptions, type UseQueryResult } from "@tanstack/react-query"
import { useRef } from "react"
import { tokenRefused } from "./client"
import { useLive } from "./live"
import type { Chain } from "./types"

/**
 * A query whose key moves with the data's version, keeping its last answer (and `error`)
 * while newer versions' requests fail: TanStack's placeholder lasts only while a request is
 * pending, so one lost answer would blank the page and close a ticket being typed on it.
 * `question` is the key without its version; an answer to another question, or for another
 * account, is never shown in its place, and a refusal for want of the token keeps nothing.
 */
export function useHeldQuery<T, K extends QueryKey>(options: UseQueryOptions<T, Error, T, K>, question: readonly unknown[]): UseQueryResult<T> {
  const { accountScope } = useLive()
  const query = useQuery(options)
  const last = useRef<{ asked: string; data: T; failure: Error | null } | null>(null)
  const asked = JSON.stringify([accountScope, ...question])
  if (last.current?.asked !== asked || tokenRefused(query.error)) last.current = null
  if (query.isSuccess && !query.isPlaceholderData) last.current = { asked, data: query.data, failure: null }
  else if (query.error && last.current) last.current.failure = query.error
  const held = last.current
  return held?.failure ? { ...query, data: query.data ?? held.data, error: held.failure } as UseQueryResult<T> : query
}

/**
 * Several expiries' chains by ID, each kept while its next version loads or fails:
 * useQueries gives placeholders no previous answer.
 */
export function useHeldChains(symbol: string, ids: readonly string[], answers: readonly { data?: Chain; error: unknown }[]): Map<string, Chain> {
  const { accountScope } = useLive()
  const scope = `${accountScope}/${symbol}`
  const last = useRef({ scope, chains: new Map<string, Chain>() })
  const kept = last.current.scope === scope ? last.current.chains : new Map<string, Chain>()
  const chains = new Map<string, Chain>()
  ids.forEach((id, i) => {
    const chain = answers[i]?.data ?? (tokenRefused(answers[i]?.error) ? undefined : kept.get(id))
    if (chain) chains.set(id, chain)
  })
  last.current = { scope, chains }
  return chains
}
