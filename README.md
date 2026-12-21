# OpenPort

[![CI](https://github.com/armanruzgar/openport/actions/workflows/ci.yml/badge.svg)](https://github.com/armanruzgar/openport/actions/workflows/ci.yml)

[![OpenPort, the open-source options trading simulator: practise prop-style evaluations on option chains, with analytics you can check](site/social-preview.png)](https://openport.markets/)

> **This page and `docs/` describe openport 0.6.0.** Homebrew and Docker install the
> newest version on the [releases page](https://github.com/armanruzgar/openport/releases),
> which is 0.5.1 until 0.6.0 is listed there. `openportd --version` prints the version you
> have (with Docker, `docker run --rm ghcr.io/armanruzgar/openport --version`);
> 0.5.1's documentation is [at its tag](https://github.com/armanruzgar/openport/tree/v0.5.1).
>
> **Cboe's free feed does not work at present.** Since 20 November 2026 Cboe has refused
> every openport request with HTTP 403, so the default feed shows no quotes. Start on the
> [demo market](docs/first-ten-minutes.md), whose simulated prices need no data and no
> key, or connect [another provider](#providers).

Self-hosted options analytics and a trading simulator on your own market data. Plug in
the provider you already pay for, or start on the simulated demo market, and get a
live web terminal: option chains with implied volatility and Greeks computed by OpenPort
itself, smiles and term structure, gamma, vanna, delta, charm and vomma exposure maps,
and paper accounts that trade those chains under prop-firm evaluation rules, with
multi-leg strategies, a chart of the underlying and replays of recorded days. Trade
stock and ETF shares for delta hedges, covered calls and collars, with buying-power
and risk previews.

One C++20 binary runs the feed, the analytics engine, the simulator and the web
terminal. Your data and trades stay on your machine unless you enable external
notifications, which send the selected paper trading events to your channels.

**[Watch the demo on openport.markets](https://openport.markets/#demo)**: ten seconds
from the SPX chart to an order ticket on a simulated day. Or start it locally in one
command with the [quick start](#quick-start).

![The Trade page: SPX five-minute candles and the option chain on the demo market's simulated prices](docs/screenshots/trade-dark.png)

| Volatility (light theme) | Exposure |
| --- | --- |
| ![SPX smiles, term structure and forwards](docs/screenshots/volatility-light.png) | ![SPX gamma exposure by strike and expiry](docs/screenshots/exposure-dark.png) |

## At a glance

- **One C++20 process** runs the feed, the analytics engine, the simulator and the web
  server; the terminal is React and TypeScript. [Architecture](docs/architecture.md).
- **Implied volatility** in about 0.4 µs and 5.4 Newton iterations per option, and a
  full analytics pass over the SPX chain (30,182 options, 63 expiries) in about 40 ms.
- **Within a few hundredths of a vol point** of Cboe's published IVs: median
  differences of 0.012 (SPX), 0.030 (QQQ) and 0.028 (SPY) out of the money.
- **A prop-firm-style simulator**: orders fill against the quotes the feed displays,
  under evaluation rules, with optional latency and simulated size impact, and a
  hash-chained journal that survives restarts.
- **2,307 C++, 1,420 web and 253 Python tests** (CI, 13 November 2026), built with
  GCC 13 on Ubuntu and Apple Clang on macOS, warnings as errors.

Timings are medians on an Apple M2 Max: the IV solve from `openport_bench`, and the SPX
pass (over 23 passes) and the Cboe comparison on live data during the session, all on
2026-09-24. [How the numbers are made](docs/methods.md).

No market open, or no data? The **demo market** plays simulated trading days you can
trade: twenty scenarios, including SPX, SPY, QQQ, XSP, NDX, RUT and VIX options,
from a reversal or a selloff to an afternoon waterfall, a pin into the close or a
position held overnight and over a weekend. Each run uses a fresh or repeatable seed,
with generated prices labelled as simulated on every page:

![The demo market: five of its simulated days, then SPX and QQQ trading one of them at 120 times real time](docs/screenshots/demo-market.gif)

## What you get

- **Analytics**: the chain with bid/mid/ask IV, Greeks, volume and liquidity; SVI
  smiles and term structure; model-free IV, skew, realized volatility and IV rank;
  gamma, vanna, delta, daily charm and vomma exposure with flips, signed walls,
  positioning conventions and 0DTE/ex-0DTE slices.
- **Evaluations**: daily loss bases, static or trailing floors, best-day and
  per-trade consistency, minimum days and trades, flat time, news and holding
  restrictions, instrument and opening-hour limits, and two-step evaluations.
  Custom plans add payout rules, scaling, reset costs and limits; funded plans
  stay hidden in the terminal unless already funded or explicitly enabled.
- **Orders and strategies**: up to four opening legs, rolls, trailing stops,
  stop-limits, OCO/OTO chains and brackets that protect partial remainders. Flatten
  works until flat: spreads close as one order and exits stay until the last contract
  is closed, with limit flatten overnight and in curb. EXTO/GTC_EXTO, timestamp GTD
  and conditions on another symbol, a study or the time of day support entries and exits.
- **Fills and fees**: displayed-size fills, optional Conservative latency and impact,
  inside fills, an optional seeded [queue model](docs/paper-trading.md#queue-fills)
  for resting limits, [walking limits](docs/paper-trading.md#walking-limits) and
  [itemized fees](docs/paper-trading.md#fees). These estimate depth and queue from the
  displayed quotes and prints, not an exchange's real queue position.
- **Margin and shares**: cash, IRA and margin accounts, strategy or portfolio margin,
  house requirements and optional IV shocks; share trades for hedges, covered calls
  and collars, with buying-power previews.
- **Risk**: held-book warnings, what-if adjustments, P&L profiles by date and IV,
  beta weighting to SPY/SPX, spot × vol × time scenarios, cited historical stress,
  historical VaR/expected shortfall, Greek history, scoped exposure caps and
  risk-metric alerts, probability cones and a reduce-only kill switch.
- **Journal**: whole trades across rolls, entry/exit context, excursions, R-multiples,
  a P&L calendar and exports carrying attempt and replay-run identity.
- **Replay and playbooks**: multi-day runs, stepping, in-app verification and stress
  scenarios; versioned setups, joint backtests and live paper forward tests.
- **Scripting and alerts**: an OpenAPI contract, a Python client and an MCP server;
  account alerts in the terminal and to Discord, Telegram, ntfy or a webhook, with a
  [notification history](docs/api.md#notification-history) for a terminal opened later.

The [full feature list](docs/features.md) has every rule, order type and report.
On delayed data, a pass is practice, not proof of real-time performance.

## Quick start

On a Mac, with Homebrew (Apple Silicon needs macOS 15 or later; Intel builds from source):

```bash
brew tap armanruzgar/openport https://github.com/armanruzgar/openport
brew install openport
brew services start openport
openportd --print-url --open --write-token-file "$(brew --prefix)/var/openport/write-token"
```

The last command opens the terminal with its saved token. The service's own flags and
provider keys go in [two settings files](docs/install.md#homebrew). For a foreground
session instead, stop the service and name the terminal's files, which 0.5.1 does not
find by itself:

```bash
brew services stop openport
openportd --open --web-root "$(brew --prefix)/opt/openport/share/openport/web"
```

Anywhere with Docker:

```bash
docker run --rm --name openport -p 127.0.0.1:8080:8080 -v openport:/var/lib/openport ghcr.io/armanruzgar/openport
```

Then open the link it prints. The `openport` volume keeps your accounts and chart
history between runs. [docker-compose.yml](docker-compose.yml) runs the same image as a
service.

Either way, open **Replay** and start a day under **Demo market**: it needs no key and no
market data. The default feed, Cboe's delayed quotes, is refused at present, so for market
data set `--provider` and its key ([providers](#providers)).

From source (CMake 3.25+, a C++20 compiler, Boost 1.83+, OpenSSL 3, zlib, zstd and
Node 22.12+):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j3
(cd web && npm ci && npm run build)
./build/apps/openportd --open --provider demo --web-root web/dist
```

New to it? [Your first ten minutes](docs/first-ten-minutes.md) starts a simulated day,
passes an evaluation with one trade and reads it in the journal.

[Installation](docs/install.md) covers your own provider, Compose, release archives,
recording and hosting a public demo.

## Providers

| Provider | `--provider` | Data | Key |
| --- | --- | --- | --- |
| Demo | `demo` | Simulated SPX, SPY, QQQ, XSP, NDX, RUT and VIX days | none |
| Cboe delayed | `cboe` (default) | 15-minute delayed index and equity option chains; Cboe has refused openport's requests (HTTP 403) since 20 November 2026 | none |
| Databento | `databento` | Real-time OPRA quotes, trades and open interest | `DATABENTO_API_KEY` |
| Massive | `massive` | Real-time or delayed chain snapshots, by plan | `MASSIVE_API_KEY` |
| ThetaData | `thetadata` | Snapshots from your local Theta Terminal | Theta Terminal login |
| Tradier | `tradier` | Chain snapshots, real-time in production, delayed in its sandbox | `TRADIER_ACCESS_TOKEN` |
| tastytrade | `tastytrade` | DXLink quotes from a funded brokerage account | `TASTYTRADE_CLIENT_SECRET`, `TASTYTRADE_REFRESH_TOKEN` |
| Charles Schwab | `schwab` | Trader API chain snapshots, real-time or delayed as each response states | `SCHWAB_CLIENT_ID`, `SCHWAB_CLIENT_SECRET`, `SCHWAB_REFRESH_TOKEN` |
| Alpaca | `alpaca` | Equity and ETF option snapshots, free indicative feed or OPRA; no SPX | `APCA_API_KEY_ID`, `APCA_API_SECRET_KEY` |
| Interactive Brokers | `ibkr` | Client Portal snapshots through your logged-in local gateway | gateway login |
| Replay | `replay` | A recording played back as the feed | none |

Every provider but Cboe, Demo and Replay is tested against sample responses and has
not yet been run live with a key. Run `openport-probe --certify PROVIDER SYMBOL`
and attach its redacted JSON/Markdown reports to a
[provider report issue](https://github.com/armanruzgar/openport/issues/new?template=provider-report.yml).
[Certification commands and limits](docs/providers.md#live-certification-reports).
The broker adapters read market data only.
`--fallback-provider NAME` keeps a second feed ready to take over an underlying while
the main one is stale or failing.
On a polled feed (every provider but Databento, tastytrade, Demo and Replay, and
without a fallback), the terminal's symbol search adds an underlying
[while openportd runs](docs/api.md#subscribing-while-running), until it restarts.
[Configuration](docs/configuration.md) has each provider's details and the main
flags; `openportd --help` lists every flag.

## Documentation

- [Your first ten minutes](docs/first-ten-minutes.md): a simulated day, one evaluation, one trade
- [Features](docs/features.md): everything the terminal and simulator do
- [Installation](docs/install.md): Homebrew, Docker, Compose, source and public demos
- [Upgrade and backup](docs/upgrade-and-backup.md): restore, roll back and repair journals
- [Remote and phone access](docs/remote-access.md): Tailscale and an authenticated HTTPS proxy
- [Configuration](docs/configuration.md): providers, flags, update checks and security
- [Paper trading](docs/paper-trading.md): orders, fills, rules, the journal and reason codes
- [Playbooks](docs/playbooks.md): setups, staged orders, pass odds and batch backtests
- [Flow](docs/flow.md): time and sales and net premium; [analysis portfolios](docs/analysis.md)
  for positions held elsewhere
- [How the numbers are made](docs/methods.md): forwards, IV, Greeks, exposure, accuracy
  and performance, with [volatility metrics](docs/volatility.md), [SVI](docs/svi.md)
  and [American analytics](docs/american-analytics.md)
- [API and scripting](docs/api.md): routes, the Python client and the MCP server
- [Architecture](docs/architecture.md), [runtime notes](docs/runtime.md),
  [scenarios](docs/scenarios.md) and [writing a provider adapter](docs/providers.md)

See [CONTRIBUTING.md](CONTRIBUTING.md) for development and pull requests, and
[SECURITY.md](SECURITY.md) to report a vulnerability privately.
Ask setup questions, share practice workflows and discuss ideas in
[GitHub Discussions](https://github.com/armanruzgar/openport/discussions).

## License

MIT. Not investment advice. The third-party code and fonts that releases include,
with their licences, are listed in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)
and, for the web terminal, in [web/public/THIRD_PARTY_NOTICES.txt](web/public/THIRD_PARTY_NOTICES.txt).
