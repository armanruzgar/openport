# Terminal controls and saved layouts

All trades, fills, exercises and assignments in OpenPort are simulated. The
terminal uses the configured feed's prices and timestamps, including its delay.
A chart overlay or expected move is a derived estimate, not an executable quote.

## Keyboard and touch

Press **?** or the **?** button for the shortcut dialog. **Ctrl/Cmd+K** opens
symbol search over the server's subscribed underlyings. Arrow through the search
results and press Enter to jump. A symbol the server does not carry can be added
there: type it and press Enter, or **Subscribe to NVDA**, and the terminal opens it,
waiting for its first snapshot (the feed polls it from its next cycle). The search
also lists those added while the server runs, each with a button that removes it once
no account holds, works or watches anything on it. Additions last until openportd
restarts; to keep one, add it to `--symbols`. A server whose underlyings are fixed
(the demo market, a replay, Databento, tastytrade or a feed with a fallback) says so
instead, and adding needs the server's write access ([runtime subscriptions](api.md#subscribing-while-running)).
Number keys select the sidebar pages in their displayed order; left/right outside
the chain retain the existing previous/next-expiry behavior.

Tab into a chain quote. Up/down moves through strikes, left/right chooses calls
or puts, and Home/End jumps to the first/last strike. **B** prefills a buy at the
ask; **S** prefills a sell at the bid. Enter on a quote opens the ticket for that
cell: buy at the ask, sell at the bid.
These actions use the latest loaded quote and retain the server's trading checks.
In strategy mode they add or remove a leg using the same rules as clicking quotes.

Inside a ticket, Enter from a non-editable control moves focus to its order
review; buttons and toggles keep Enter for their own action, and Enter in a field
submits the form like its submit button. Escape closes the ticket and keeps any
strategy legs already picked; native modal dialogs trap focus and restore it when closed.
On Positions, focus a position row and press **F** to open that contract's
existing close ticket. It does not flatten the entire account or bypass review.
Shortcuts ignore editable inputs, composition and held-key repeats.

Below 640px the chain shows one side, switched with **Calls / Puts**, and the
compact strike, IV, bid and ask columns. Desktop column preferences remain saved.
Tickets use a bottom sheet with the same form, review and trading checks; larger
touch controls and internal panel scrolling keep the page usable at 375px.

## Preferences and workspaces

Each symbol remembers its strike window, Quotes/Greeks selection, liquidity
columns, single/strategy ticket mode and stacked-expiry selection in localStorage.
The chart remembers its interval, visibility and study settings. Storage errors
fall back to defaults or keep the current in-memory choice; private-browser
restrictions do not block trading controls.

**Workspaces** saves a named snapshot of the current symbol, hash route (including
expiry), chain preferences and chart settings. Saving an existing name replaces
it. Restore or delete a workspace from the same dialog. Up to 20 workspaces are
kept locally. Drawings remain associated with their symbol, independently of
workspace selection. Neither workspace restoration nor a pop-out changes the
paper account or submits an order. A pop-out opens in the same origin with this
tab as its opener, so the browser copies the tab's session write token into it;
the token never goes in the pop-out's address. Restoring a workspace, or changing
the ticket mode in another tab, clears the open ticket and picked legs, as the
Single / Strategy toggle does.

**Stack expiries** adds collapsible sections below the selected chain. Only opened
sections and expiries needed by strategy legs are fetched. Each chain renders a
small window of rows, with overscan and native table spacer rows. Unchanged visible
rows are memoized across quote updates. The server still returns the requested
chain; windowing reduces browser rendering work, not response size.

## Watchlist and notifications

Expand **Watchlist** to see the subscribed symbols, last underlying price, change
against the prior available daily candle, nearest-active-expiry ATM IV, IV rank
and derived one-standard-deviation expected move. Missing history and analytics
remain missing. Parity spot and proxy IV history are marked. Expected move is
`spot × ATM IV × sqrt(days / 365)`; the selected expiry and market-data timestamp
are shown. It is not a forecast or a guarantee of price bounds.

The bell opens the notification drawer under the header. It retains up to 200
recent events across accounts: observed fills, assignments/exercises, dividends,
rule breaches and browser/server alert firings. It shows the current account and
source plus browser price alerts. **Mark all read** clears unread badges;
**Clear** removes that scope's local history. Toasts remain available, and fills
are recorded even when fill toasts are disabled. Receipt times are explicitly
browser receipt times, not invented market timestamps.

The drawer records the events the browser observes after its initial account
snapshot and persists them locally. It also reads what openportd kept
([`GET /api/notifications/history`](api.md#notification-history)) when it opens and
every 30 seconds, and adds the kinds a browser cannot see for itself: a feed stall,
a floor warning (entering or leaving the $500 band), a staged playbook order, and
every firing of a server alert, the earlier firings of a repeating one included. So
a terminal opened later, or on another device, shows those that happened while no
browser was open. They join the drawer unread, without a toast or a sound, and each
is taken once per account: one you clear does not come back. openportd keeps the
latest 200 per account in memory, so a restart of openportd forgets them. Fills,
assignments, exercises and rule trips stay in the account (Orders and Journal) and
are announced as the browser observes them; each server alert also keeps its fire
count and last firing time (the header's alerts dialog, `GET /api/alerts`). To have
notifications delivered while away, configure an
[external notification channel](runtime.md#external-notifications) (a webhook, ntfy,
Discord or Telegram), which delivers each as it happens.

## Chart studies and annotations

SMA and EMA use loaded closing prices and a configurable 2–200-bar period (default
20); a period typed outside that range is not applied, and the field returns to the
period in use when it loses focus or Enter is pressed. EMA starts at the first
complete SMA. Bollinger bands use that SMA plus/minus
two population standard deviations. Studies have a full-period warm-up and are
calculated before the visible window, so panning does not restart the average.
They are derived from the loaded history, which may be shorter than a full session.

The VWAP calculation uses typical price `(high + low + close) / 3`, weighted by
bar volume and reset by New York calendar date. A missing volume makes that
session unavailable. **The current candle endpoint supplies OHLC without volume,
so the chart does not offer VWAP.** The VWAP study appears once the loaded bars carry
volume. No volume is fabricated or substituted with option-chain volume. Enabling a
real VWAP display requires a future volume-bearing underlying candle source/API.

**Draw level** places a horizontal annotation with one chart tap. **Draw trendline**
uses two taps on different bars. **Cancel drawing** exits drawing mode. The
**Drawings** section also accepts numeric prices and actual loaded bar timestamps,
so drawing does not require a pointer. It lists saved annotations and their remove
actions. A horizontal line's **Create price alert** opens the existing alert form
at that level; adding the alert still requires the form's confirmation.

Up to 100 drawings are stored per symbol. Trendlines retain their actual candle
timestamps across intervals and are shown when both anchors are in the loaded
history. Annotations are user input, not market observations. Windows on the same symbol
share its drawings, and its Analyze candidates: each adds to what the others have saved.

## Multiple monitors

The chain, chart, positions and orders offer **Open in new window** actions using
ordinary hash routes. Pop-ups depend on browser permission; the links also support
normal link navigation. Each window runs its own terminal connection and refreshes
its own data. At widths of at least 1536px, Positions and Orders can be shown beside
one another with **Positions + orders**; narrower screens show the selected page.
