import { useLive } from "../api/live"
import { errorText } from "../lib/errors"

/** Says that what is shown is the last data received, its update having failed. While the connection is down the banner above every page says so. */
export function NotUpdating({ error, className = "" }: { error: unknown; className?: string }) {
  const { offline } = useLive()
  return error && !offline ? <p role="status" className={`text-xs text-warn ${className}`}>Showing the last data received; its update failed: {errorText(error)}</p> : null
}
