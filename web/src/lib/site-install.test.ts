// @vitest-environment jsdom
import { afterEach, beforeEach, expect, it, vi } from "vitest"
import html from "../../../site/index.html?raw"
import script from "../../../site/install.js?raw"
import terminalScript from "../../../site/site.js?raw"
import tapeData from "../../../site/tape-data.js?raw"

beforeEach(() => { document.documentElement.innerHTML = html })
afterEach(() => { vi.clearAllTimers(); vi.useRealTimers(); vi.restoreAllMocks(); vi.unstubAllGlobals() })
function start() { new Function(script)() }

it("keeps Docker available without JavaScript and points Docs at the first ten minutes", () => {
  expect(document.getElementById("install-command")!.textContent).toContain("docker run")
  const docs = [...document.querySelectorAll("a")].find(a => a.textContent?.includes("Docs"))!
  expect(docs.href).toContain("docs/first-ten-minutes.md")
  expect(document.querySelector('a[href="https://github.com/armanruzgar/openport/discussions"]')).not.toBeNull()
})

it("switches the command and explanation with mouse and keyboard using one tab stop", () => {
  start()
  // site.js reveals the tabs, as it does every [data-js] control; a hidden tab cannot take focus.
  document.querySelector<HTMLElement>('[role="tablist"]')!.hidden = false
  const brew = document.getElementById("install-homebrew")!
  brew.click()
  expect(document.getElementById("install-command")!.textContent).toContain("openportd --print-url --open")
  expect(document.getElementById("install-description")!.textContent).toContain("Intel")
  expect(brew.getAttribute("aria-selected")).toBe("true")
  brew.dispatchEvent(new KeyboardEvent("keydown", { key: "ArrowLeft", bubbles: true }))
  expect(document.getElementById("install-command")!.textContent).toContain("docker run")
  expect(document.activeElement?.id).toBe("install-docker")
  expect(document.querySelectorAll('[role="tab"][tabindex="0"]')).toHaveLength(1)
})

it.each(["", "https://demo.example.com", "http://deployed.openport.dev", "javascript:alert(1)", "https://user:pass@deployed.openport.dev", "https://deployed.openport.dev/#token=secret"])("hides absent, placeholder or unsafe demo URL %s", url => {
  const demo = document.getElementById("hosted-demo")!
  demo.dataset.demoUrl = url
  start()
  expect(demo.hidden).toBe(true)
  expect(demo.hasAttribute("href")).toBe(false)
})

it("reveals the browser demo only after an HTTPS URL is configured", () => {
  const demo = document.getElementById("hosted-demo")! as HTMLAnchorElement
  demo.dataset.demoUrl = "https://deployed.openport.dev"
  start()
  expect(demo.hidden).toBe(false)
  expect(demo.href).toBe("https://deployed.openport.dev/")
})

it("copies the displayed terminal command even after switching install tabs, with a manual fallback", async () => {
  vi.useFakeTimers()
  vi.stubGlobal("matchMedia", () => ({ matches: true, addEventListener: vi.fn() }))
  vi.stubGlobal("IntersectionObserver", class { observe() {} })
  Object.defineProperty(HTMLElement.prototype, "scrollIntoView", { configurable: true, value: vi.fn() })
  const writeText = vi.fn().mockResolvedValue(undefined)
  Object.defineProperty(navigator, "clipboard", { configurable: true, value: { writeText } })
  start()
  new Function(terminalScript)()
  document.getElementById("install-homebrew")!.click()
  document.querySelector<HTMLButtonElement>('[data-cmd="install"]')!.click()
  const result = document.querySelector<HTMLElement>("#out .res")!
  expect(result.textContent).toContain("Needs Homebrew on macOS")
  const command = result.querySelector("code")!.textContent!
  document.getElementById("install-docker")!.click()
  result.querySelector("button")!.click()
  await Promise.resolve()
  expect(writeText).toHaveBeenCalledWith(command)
  writeText.mockRejectedValue(new Error("denied"))
  result.querySelector("button")!.click()
  await Promise.resolve()
  expect(document.getSelection()!.toString()).toBe(command)
  expect(document.getElementById("hosted-demo")!.hidden).toBe(true)
})

/** The tape as a visitor on this day sees it, held still, with repeatable draws. */
function showTape(today: Date) {
  vi.useFakeTimers()
  vi.setSystemTime(today)
  let seed = 7
  vi.spyOn(Math, "random").mockImplementation(() => (seed = seed * 48271 % 2147483647) / 2147483647)
  vi.stubGlobal("matchMedia", () => ({ matches: true, addEventListener: vi.fn() }))
  vi.stubGlobal("IntersectionObserver", class { observe() {} })
  new Function(tapeData)()
  new Function(terminalScript)()
  return [...document.querySelectorAll("#tape-rows .k")].map(k => k.textContent!.trim().split(/\s+/)[1])
}

it.each([
  ["a Monday", new Date(2026, 9, 5, 12), ["09Oct", "16Oct"]],
  ["a Friday, whose own expiry is over", new Date(2026, 9, 9, 18), ["16Oct", "23Oct"]],
  ["Christmas and New Year's Day on Fridays", new Date(2026, 11, 21, 12), ["24Dec", "31Dec"]],
  ["the Thursday before a closed Friday", new Date(2026, 11, 24, 12), ["31Dec", "08Jan"]],
  ["Good Friday", new Date(2027, 2, 22, 12), ["25Mar", "02Apr"]],
  ["Juneteenth on a Saturday", new Date(2027, 5, 14, 12), ["17Jun", "25Jun"]],
  ["New Year's Day on a Saturday, which closes no Friday", new Date(2027, 11, 27, 12), ["31Dec", "07Jan"]],
  ["years from now", new Date(2031, 4, 7, 12), ["09May", "16May"]],
])("prints the tape on the next two weekly expiries from %s", (_, today, expiries) => {
  const shown = showTape(today)
  expect(shown).toHaveLength(18)
  expect([...new Set(shown)].sort()).toEqual([...expiries].sort())
})

it("labels the tape as simulated and carries no provider's quotes or dates", () => {
  showTape(new Date(2026, 11, 21, 12))
  const note = document.getElementById("tape-note")!
  expect(note.hidden).toBe(false)
  expect(note.textContent).toBe("# simulated prints from OpenPort’s demo market, not real prices. Held still for reduced motion.")
  document.querySelector<HTMLButtonElement>('[data-cmd="tape"]')!.click()
  expect(document.querySelector("#out .res")!.textContent).toContain("not real prices")
  expect(tapeData).toMatch(/^\/\* Generated quotes, not market data: OpenPort’s simulated demo market/)
  expect(tapeData).not.toMatch(/cboe/i)
  const chains = (window as unknown as { CHAINS: Record<string, { quotes: unknown[][] }> }).CHAINS
  expect(Object.keys(chains)).toEqual(["SPXW", "SPY", "QQQ"])
  for (const { quotes } of Object.values(chains)) expect(new Set(quotes.map(q => q[0]))).toEqual(new Set([0, 1]))
})

it("captions the published screenshots as the simulated demo market", () => {
  const section = document.querySelector("[aria-labelledby=screenshots-title]")!
  expect(section.textContent).toContain("All prices, trading and P&L are simulated.")
  expect(section.innerHTML).not.toMatch(/cboe|delayed/i)
  expect(html).not.toMatch(/real option chains/)
})

it("starts new users on the demo market and says that Cboe refuses the default feed", () => {
  start()
  const description = document.getElementById("install-description")!
  for (const tab of ["install-docker", "install-homebrew"]) {
    document.getElementById(tab)!.click()
    expect(description.textContent, tab).toContain("demo market under Replay")
    expect(description.textContent, tab).toContain("has refused OpenPort’s requests since 20 November 2026")
  }
})
