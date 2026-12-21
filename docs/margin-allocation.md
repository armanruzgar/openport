# Exact strategy margin allocation

The rules are in [paper trading](paper-trading.md). Allocation is independent for
each underlying. Contract quantities are integers; monetary inputs are integer
micro-dollars, with exact rational arithmetic for proportional position values.

## Integer model

Start with all shorts naked (cash-secured puts for cash accounts and IRAs), all
longs paid for, and short shares holding their short-sale requirement. Maximize
the saving from this baseline using these nonnegative variables:

- For each short option, its integer quantity assigned to its expiry's pool.
- For each long option and each eligible earlier or equal short expiry, its
  integer quantity assigned to that pool.
- An integer quantity for each legal straddle or share-cover pair.
- A reserve for each pool, measured in tenths of a dollar (one strike mill times
  the standard 100 multiplier). It costs 100,000 micro-dollars per reserve unit.

Each position has a capacity constraint. A pair consumes the same number of
contracts from both positions. A short share lot has two separate roles, as in
the existing rules: a long call may protect its short-sale requirement while it
also covers a short put. These roles have separate capacities; the short-sale
requirement is charged only once. Odd share remainders retain their own charge.

Each pool's reserve is at least the negative sum of its allocated intrinsic
payoffs at zero and every eligible long strike. Its net call quantity must be
nonnegative. This describes the complete worst loss: between strikes the payoff
is linear, a short strike can only bend it downward (so cannot introduce a strict
minimum), and a nonnegative call tail excludes an unbounded loss. Reserves need
not be branched: integer allocations give integer reserve units automatically.

Cash accounts have no option pools or straddles. IRAs have pools but no straddles.
Share relations and naked house uplifts use the same account rules as before. A
short's naked requirement is only its coefficient in the baseline: whether its rate is
20% of spot or a broad-based index's 15% changes no constraint and no step of the proof.

## Why this is the optimum

Every legal partition maps to the model. A vertical is a two-leg pool; leaving
its short naked represents the cap at naked cost. Multiple pools with the same
short expiry can be merged because the worst loss of their sum is no greater
than the sum of their worst losses. Naked residuals and the other pairs are
represented directly. Conversely, an integer feasible solution specifies a legal
partition with exactly its stated requirement. Thus minimizing the model is
equivalent to minimizing over all permitted whole-contract allocations.

The simplex dictionary supplies proposals only. For the savings LP `max c*x`
subject to `A*x <= b`, `x >= 0`, the implementation checks rational prices `y >= 0`
with `A^T*y >= c`. Their exact `b*y` is an upper bound on possible savings by weak
duality. Prices are repaired through capacity rows; pool reserve price sums are
capped first. Every repair preserves earlier constraints. Integer primal
allocations, capacities, payoff reserves, and costs are recomputed exactly.
If quantized prices leave a gap smaller than a dollar, the proposed basis's dual
equations are solved by rational elimination and checked again. This avoids
branching on a few micro-dollars of price error amplified by large quantities.
Rounding the resulting requirement lower bound upward to micro-dollars is valid
because published requirements are integral micro-dollars. When all saving
coefficients are integers, their greatest common divisor gives a stronger exact
lattice bound. A pool reserve's step is the gcd of its payoff coefficients times
100,000, since it is the maximum of those integer payoffs. Rational coefficients
use the ordinary micro-dollar bound instead.

A fractional allocation is split into `x <= floor(x)` and `x >= floor(x)+1`.
Both branches must be exhausted or certified unable to beat the incumbent.
Infeasible branches require an exact Farkas certificate (`y >= 0`, `A^T*y >= 0`,
`b*y < 0`). Floating-point infeasibility, equality, or near-integrality alone is
never accepted as proof. Pools are priced first without the dense straddle
columns and initially only the endpoint payoff constraints; their certificate is
still checked against every column. Unused constraint prices are zero. If this
does not prove optimality, all payoff constraints are priced, then all pair
columns are introduced. The final model includes every permitted allocation.

The union of allocations for two books is feasible for their combined book;
merging same-expiry pools cannot raise cost. Exact optimization therefore cannot
require more than the two separate requirements together. Upward rounding once
per underlying preserves this inequality. This argument concerns identical
underlying prices, account policies and compatible position values.

## Determinism and fallback

Symbols, expiries, columns, pivot ties and branch order are deterministic. The
work budget is counted per underlying in units of one simplex dictionary cell
visited. From replay driver 13 the exact checks count too, as they are done: each
matrix cell they sweep (dual bounds, basis equations and whole-contract validation)
is one unit and each exact rational operation 400 units, about what one costs
against a dictionary cell on a GitHub runner. The budget is 10,000,000 units, three
to four milliseconds of work there. Runs recorded with drivers 1–12 keep their
budget of 50,000,000 units of pivots alone, each basis elimination charged its cubic
bound before it starts and the exact checks not counted, which let an irregular
book run for 20–50 ms before it was certified or gave up. Either way at most 128
allocation resources and 1,000,000 matrix cells are allowed. Rational arithmetic uses checked
signed 128-bit intermediates. The floating-point proposal dictionary scales both
payoff units and quantities; published costs and certificates remain unscaled
exact values. Exhausting
a limit or failing to certify a numerical proposal returns the retained bounded
allocator and reports `allocation: "bounded"`. Such a result is feasible and
conservative but carries no optimality or subadditivity claim. The bounded allocator's
answer depends on the order it meets the legs in, so every caller's legs are taken in
symbol order, the order the account's own book gives, and the same book gets the same
requirement however it is listed. `exact` is emitted
only after proof, including the min-cost-flow shortcut for books of naked shorts
whose pools cannot improve their requirement. No cutoff uses the wall clock.

The exact requirement is rounded upward once per underlying. Individual parts
receive successive differences of the rounded cumulative rational cost, so their
integer micro-dollar amounts sum to that total. Older recorded runs without the
`exact_margin` driver flag keep their previous allocation and rounding behavior.

## Solving each book once

A paper account asks for its margin several times in every transaction: for the
snapshot it publishes, for the buying power each working order reserves, and for
every preview and what-if, each on a copy of the account. Each account keeps the
answers it has solved, one underlying at a time, by every input the allocation reads:
the account type, house percentage and allocator; the underlying's shares and their
value; and each option's contract, signed quantity, buy-back value, the spot its
naked rule reads and the instant it expires under the calendar in force (an
announced early close moves it, under the same symbol). An underlying whose inputs
are unchanged is not solved again; a new mark, fill, spot or calendar solves it
again. The copies a transaction or a preview makes share the account's answers,
which is safe because no two different inputs share an answer. The account keeps
its 256 most recently used answers. They are never journaled and change no
requirement: the same inputs always give the same answer.

## Validation and cost

The tests compare 2,400 small books with an independent exhaustive partition
oracle, including cash, IRA and margin accounts and house uplifts. Separate
rational-value regressions check fractional micro-dollar buy-back values and
odd short-share remainders. Seed
`0xF490123` checks 20,736 margin pairs and 5,423 allowed IRA pairs: zero
subadditivity violations and zero fallbacks with the work drivers 1–12 allowed;
driver 13's budget leaves a few dozen of those 78,477 solves, the costliest, to the
bounded allocator. Tests also cover integer branching,
forced resource-limit reporting, a large-quantity certificate, share covers,
deterministic journals, and verification/resumption of both driver choices. A test
counts the work units of an irregular 15-leg book, which driver 12 certifies and
driver 13 gives up on within its budget.

`bench/bench_margin.cpp` times these books, and the Margin benchmark workflow runs it
on a GitHub runner on demand (`gh workflow run bench.yml`, `-f os=macos-15` for the
macOS runner). The CPU medians below are five Release repetitions on GitHub's macOS
15 runner (Apple Silicon, three shared cores) at commit `b1e233dc`, on 11 November
2026, when the Ubuntu runners could not install packages. Timings are measurements,
not limits: the budget counts work, never time. Each benchmark also publishes whether
the book was certified (`exact`) and the work units it took (`units`). The regular
books need far less than the budget: both drivers certify them with the same work,
so they are timed under driver 13 alone.

| Book | Driver 12 | Driver 13 |
| --- | ---: | ---: |
| 14 mixed-expiry legs | same work | 0.19 ms |
| 80 mixed-expiry legs | same work | 2.50 ms |
| 80 legs, quantities multiplied by 10,000 | same work | 2.76 ms |
| 80 fragmented short legs | same work | 0.37 ms |
| Adversarial 13-leg seeded book | 4.1–4.7 ms | 4.90 ms, bounded |
| 16 irregular books, 15–30 legs over four expiries: median | 11.9 ms | 3.1 ms |
| The same: slowest | 38.4 ms | 4.2 ms |
| The same: certified | 9 of 16 | 7 of 16 |
| A 15-leg book of unpaired shorts over four expiries | 29.3 ms | 4.2 ms, bounded |

The adversarial book's certificate takes 10.7 million units, just over the budget, so
driver 13 answers it with the bounded allocator; its driver 12 times come from two
earlier runs on the same runner. The irregular books the old budget gave up on took
24 ms at the median before they did; under driver 13 every one gives up or finishes
within 4.2 ms. Of the seeded subadditivity sample's 78,477 solves, 24 need more than
driver 13's budget, the costliest 109 million units. The prior pairing alone took
1.05 ms for the 80-leg mixed book and 0.42 ms for the fragmented book in the same run.
The operation cap remains necessary for harder integer books; capped results are
explicitly distinguished from certified ones.

Since commit `1b684ef3` the exact solver is compiled on its own, as
`src/trading/margin_exact.cpp`, rather than with `margin.cpp`. Built by GCC 13 this
costs the stress books above time for the same work: run alternately with the build
of the commit before on one AMD EPYC 7763 Ubuntu runner (`bench.yml` with
`-f baseline=70633686`, 12 November 2026), they took 4% longer at the median and up to
14%, at most 0.28 ms a solve under driver 13 and 2.8 ms under driver 12. The smallest
irregular books did not change, and the regular books and the trading benchmarks
moved less than 2%. The simplex compiles to the same code in both builds, and keeping
the rational arithmetic out of line, as GCC did before, left the slowdown the same
book by book (on an EPYC 9V74), so where the time goes is not yet known.
