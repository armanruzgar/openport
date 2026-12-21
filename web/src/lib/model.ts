import type { Expiry, Summary } from "../api/types"
import { fixed, isNum, pct } from "./format"

const europeanIndices = new Set(["SPX", "SPXW", "NDX", "NDXP", "RUT", "RUTW", "VIX", "VIXW", "XSP"])

export function americanApproximation(symbol: string, summaryFlag: Summary["american_approximation"], style: Expiry["style"], deamericanized?: Expiry["deamericanized"]): boolean {
  if (deamericanized === true) return false
  // The selected expiry is more specific than the underlying-wide summary.
  if (style != null) return style === "american"
  return summaryFlag ?? !europeanIndices.has(symbol)
}

/** A fitted rate's standard error in points once it reaches 0.05, enough to move the decimals shown; otherwise null. */
function rateError(expiry: Expiry): number | null {
  const error = expiry.rate_fitted && isNum(expiry.rate_stderr) ? 100 * expiry.rate_stderr : 0
  return error >= 0.05 ? error : null
}

/** An expiry's rate: "4.20%", "≈4.20% ±0.65" while its own fit is that uncertain, "4.20%*" when borrowed or assumed. */
export function rateText(expiry: Expiry): string {
  const error = rateError(expiry)
  return error == null ? `${pct(expiry.rate, 2)}${expiry.rate_fitted ? "" : "*"}` : `≈${pct(expiry.rate, 2)} ±${fixed(error)}`
}

export function rateSourceHint(expiry: Expiry): string {
  const error = rateError(expiry)
  return rateSource(expiry) + (error == null ? ""
    : `; approximate: its standard error is ${fixed(error)} points, as the strikes near the money span too short a line for its slope. The forward is not affected`)
}
function rateSource(expiry: Expiry): string {
  switch (expiry.rate_source) {
    case "parity": return "Fitted from put-call parity"
    case "term": return "Borrowed from this underlying's longer expiries"
    case "curve": return `From the ${expiry.rate_curve_symbol ?? "European index"} parity curve: American-style parity is distorted by early exercise`
    case "assumed": return "Assumed flat rate: add SPX to get a market-implied curve"
    default: return expiry.rate_fitted ? "Fitted from put-call parity" : "Borrowed from this underlying's longer expiries"
  }
}
