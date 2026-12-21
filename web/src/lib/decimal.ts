import { useState } from "react"

/** A typed decimal as the server reads it, with a digit before the point: ".85" is 0.85. */
export const plainDecimal = (typed: string) => typed.replace(/^(-?)\./, "$10.")

/** The `pattern` of a decimal field, which takes a leading point too. */
export const decimalPattern = "([0-9]+([.][0-9]+)?|[.][0-9]+)"

/** A decimal field: the text as typed, its setter, and the decimal it stands for. */
export function useDecimalText(initial: string | (() => string) = "") {
  const [typed, setTyped] = useState(initial)
  return [typed, setTyped, plainDecimal(typed)] as const
}
