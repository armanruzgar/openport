# Copyright (c) 2026 OpenPort contributors. MIT License.
import asyncio
from datetime import datetime, timezone
from types import SimpleNamespace

import pytest
from openport import ApiError, Client
from openport.bot import Runner, Strategy
from conftest import TIME


class Recorder(Strategy):
    def __init__(self):
        self.calls = []

    def on_start(self): self.calls.append(("start",))
    async def on_tick(self, tick): self.calls.append(("tick", tick))
    def on_bar(self, symbol, bar): self.calls.append(("bar", symbol, bar))
    def on_fill(self, fill): self.calls.append(("fill", fill))
    def on_stop(self): self.calls.append(("stop",))


def market_time(stub, seconds):
    """Set the time the synthetic market's data has reached."""
    stub.status["underlyings"][0]["as_of"] = datetime.fromtimestamp(seconds, timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.000000000Z")


@pytest.mark.parametrize("replay", [False, True])
def test_runner_fallback_deduplicates_fills_and_emits_closed_bars(stub, replay):
    market_time(stub, 90)
    original = stub.respond
    count = 0
    def respond(method, target, headers, body):
        nonlocal count
        status, value = original(method, target, headers, body)
        if "/fills" in target:
            count += 1
            value["fills"] = [] if count == 1 else [{"id": "1", "price": "1.23", "time": TIME}]
        if "/candles" in target:
            value["bars"] = [{"t": n * 60, "o": 1, "h": 1, "l": 1, "c": 1} for n in range(count + 1)]
        return status, value
    stub.respond = respond
    strategy = Recorder()
    client = Client(stub.url)
    if replay:
        client = client.for_replay()
    runner = Runner(client, strategy, symbols=("SPX",), poll_interval=0.001, use_events=False)
    asyncio.run(runner.run(max_ticks=3))
    assert strategy.calls[0] == ("start",) and strategy.calls[-1] == ("stop",)
    assert [item[1]["id"] for item in strategy.calls if item[0] == "fill"] == ["1"]
    # The start saw bars 0 and 60: 0 had closed, 60 was still open and closes later.
    assert [item[2]["t"] for item in strategy.calls if item[0] == "bar"] == [60, 120, 180]
    if replay:
        # Only the replay's own clock is read outside its mirrored routes.
        assert all(target == "/api/replay" or target.startswith("/api/replay/") for _, target, *_ in stub.requests)


def bars(*times):
    return [{"t": t, "o": 1, "h": 1, "l": 1, "c": 1} for t in times]


@pytest.mark.parametrize("polls,delivered", [
    ([[], [0, 60], [0, 60, 120]], [0, 60]),  # no bar yet when the runner starts
    ([[0], [0, 60], [0, 60, 120]], [0, 60]),  # one bar, still open
    ([[0, 60], [0, 60, 120, 180], [0, 60, 120, 180, 240]], [60, 120, 180]),  # two close between polls
])
def test_runner_delivers_every_bar_that_closes_after_it_starts(stub, polls, delivered):
    original = stub.respond
    reads = 0
    def respond(method, target, headers, body):
        nonlocal reads
        status, value = original(method, target, headers, body)
        if "/candles" in target:
            value["bars"] = bars(*polls[min(reads, len(polls) - 1)])
            reads += 1
        return status, value
    stub.respond = respond
    market_time(stub, (polls[0] or [0])[-1] + 30)
    strategy = Recorder()
    runner = Runner(Client(stub.url), strategy, symbols=("SPX",), poll_interval=0.001, use_events=False)
    # The first read is before on_start; each tick reads once more.
    asyncio.run(runner.run(max_ticks=len(polls) - 1))
    assert reads == len(polls)
    assert [item[2]["t"] for item in strategy.calls if item[0] == "bar"] == delivered


@pytest.mark.parametrize("hook", ["on_start", "on_tick"])
def test_runner_delivers_the_bars_a_replay_step_closes_before_its_first_poll(stub, hook):
    original = stub.respond
    stepped = False
    def respond(method, target, headers, body):
        nonlocal stepped
        status, value = original(method, target, headers, body)
        stepped = stepped or (method == "PUT" and target == "/api/replay")
        if "/candles" in target:
            # A paused replay's first bar, open; then the four bars its step closed.
            value["bars"] = bars(*(range(0, 300, 60) if stepped else [0]))
        return status, value
    stub.respond = respond
    market_time(stub, 30)
    strategy = Recorder()
    setattr(strategy, hook, lambda *_: strategy.client.step_replay("09:34"))
    runner = Runner(Client(stub.url).for_replay(), strategy, symbols=("SPX",), poll_interval=0.001, use_events=False)
    asyncio.run(runner.run(max_ticks=1))
    assert stepped
    assert [item[2]["t"] for item in strategy.calls if item[0] == "bar"] == [0, 60, 120, 180]


DAY = int(datetime(2026, 9, 21, tzinfo=timezone.utc).timestamp())
CLOSE = DAY + 20 * 3600  # 16:00 in New York
OPEN = CLOSE + 63000  # 09:30 the next day


def run_across(stub, first, second, interval="1m", ticks=1, client=None):
    """The bars a run delivers that starts on the first candle read and polls the second."""
    original = stub.respond
    reads = 0
    def respond(method, target, headers, body):
        nonlocal reads
        status, value = original(method, target, headers, body)
        if "/candles" in target:
            value["bars"] = bars(*(second if reads else first))
            reads += 1
        return status, value
    stub.respond = respond
    strategy = Recorder()
    asyncio.run(Runner(client or Client(stub.url), strategy, symbols=("SPX",), interval=interval, poll_interval=0.001,
                       use_events=False).run(max_ticks=ticks))
    return [item[2]["t"] for item in strategy.calls if item[0] == "bar"]


@pytest.mark.parametrize("interval,last", [("1m", CLOSE - 60), ("5m", CLOSE - 300), ("1h", CLOSE - 1800 - 3600), ("1d", CLOSE - 23400)])
def test_a_bar_that_ended_before_the_start_is_not_new_after_the_next_open(stub, interval, last):
    # Yesterday's data ran past the bar's end, so only the bars of the new day are news.
    market_time(stub, CLOSE)
    after = [OPEN, OPEN + 86400]
    assert run_across(stub, [last - 86400, last], [last - 86400, last, *after], interval) == [OPEN]


def live(stub, monkeypatch, now, delay=900):
    """A real feed whose own clock reads now."""
    stub.provider.update(simulated=False, delay_seconds=delay)
    monkeypatch.setattr("openport.bot.time", SimpleNamespace(time=lambda: now + delay))


@pytest.mark.parametrize("started,delivered", [
    (OPEN - 1800, [OPEN]),  # before today's open: yesterday's last bar ended long ago
    (CLOSE + 75, [OPEN]),  # a minute after it ended
    (CLOSE + 50, [CLOSE, OPEN]),  # while it was open
])
def test_a_quiet_feeds_last_bar_ends_by_its_clock(stub, monkeypatch, started, delivered):
    # The last quote came at 16:00:20 and none follows it to end the 16:00 bar.
    market_time(stub, CLOSE + 20)
    live(stub, monkeypatch, started)
    assert run_across(stub, [CLOSE - 60, CLOSE], [CLOSE - 60, CLOSE, OPEN, OPEN + 60]) == delivered


def test_a_late_feed_still_delivers_the_bar_its_data_had_not_closed(stub, monkeypatch):
    # Within the session the data runs behind the feed's clock: the bar closes after the start.
    market_time(stub, OPEN + 40)
    live(stub, monkeypatch, OPEN + 70)
    assert run_across(stub, [OPEN], [OPEN, OPEN + 60, OPEN + 120]) == [OPEN, OPEN + 60]


def test_stored_bars_are_history_before_the_first_data(stub, monkeypatch):
    # openportd has just started: yesterday's stored bars, and no market time yet.
    stub.status["underlyings"][0]["as_of"] = None
    live(stub, monkeypatch, OPEN + 5)
    assert run_across(stub, [CLOSE - 60, CLOSE], [CLOSE - 60, CLOSE, OPEN, OPEN + 60]) == [OPEN]


def test_a_replay_paused_between_sessions_ends_bars_by_its_own_clock(stub):
    client = Client(stub.url).for_replay()
    client.start_replay(scenario="fixture")
    stub.replay["settled_through"] = datetime.fromtimestamp(CLOSE + 3600, timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.000Z")
    market_time(stub, CLOSE + 20)
    assert run_across(stub, [CLOSE - 60, CLOSE], [CLOSE - 60, CLOSE, OPEN, OPEN + 60], client=client) == [OPEN]


def dropping(stub, dropped, matches):
    """Close the connection without an answer on the next `dropped` requests that match."""
    original = stub.respond
    seen = []
    def respond(method, target, headers, body):
        if matches(method, target) and len(seen) < dropped:
            seen.append((method, target))
            raise ConnectionAbortedError("synthetic drop")
        return original(method, target, headers, body)
    stub.respond = respond
    return seen


@pytest.mark.parametrize("route", ["/status", "/fills", "/candles"])
def test_a_dropped_read_is_retried_with_backoff(stub, monkeypatch, route):
    seen = dropping(stub, 3, lambda method, target: route in target)
    delays = []
    async def sleep(delay): delays.append(delay)
    monkeypatch.setattr("openport.bot.asyncio.sleep", sleep)
    strategy = Recorder()
    asyncio.run(Runner(Client(stub.url), strategy, symbols=("SPX",), poll_interval=0.001, use_events=False).run(max_ticks=2))
    assert len(seen) == 3
    assert delays == [0.1, 0.2, 0.4]
    assert len([c for c in strategy.calls if c[0] == "tick"]) == 2 and strategy.calls[-1] == ("stop",)


def test_read_retries_are_limited_and_the_run_still_cleans_up(stub):
    seen = dropping(stub, 1000, lambda method, target: "/status" in target)
    strategy = Recorder()
    with pytest.raises(OSError):
        asyncio.run(Runner(Client(stub.url, backoff=0), strategy, use_events=False, read_retries=4).run())
    assert len(seen) == 5
    assert strategy.calls == [("start",), ("stop",)]
    with pytest.raises(ValueError, match="read_retries"):
        Runner(Client(stub.url), strategy, read_retries=-1)


def test_a_refusal_is_not_retried_as_a_dropped_read(stub):
    stub.failures = [(403, "TOKEN_REQUIRED")]
    with pytest.raises(ApiError):
        asyncio.run(Runner(Client(stub.url), Recorder(), use_events=False).run(max_ticks=1))
    assert len(stub.requests) == 1


def test_a_command_from_a_hook_is_never_repeated(stub):
    seen = dropping(stub, 1000, lambda method, target: method == "POST")
    class Trader(Recorder):
        def on_tick(self, tick): self.client.place_order(quantity=1, client_order_id="entry-1")
    with pytest.raises(OSError) as lost:
        asyncio.run(Runner(Client(stub.url), Trader(), use_events=False).run(max_ticks=1))
    assert len(seen) == 1
    assert lost.value.client_order_id == "entry-1"


def test_runner_history_walks_recorded_rows_and_always_stops(stub):
    original = stub.respond
    def respond(method, target, headers, body):
        status, value = original(method, target, headers, body)
        if "/fills" in target:
            value["fills"] = [{"id": "1", "time": TIME, "price": "1.23"}]
        if "/equity" in target:
            value["samples"] = [{"time": TIME, "equity": "100.00"}]
        return status, value
    stub.respond = respond
    strategy = Recorder()
    asyncio.run(Runner(Client(stub.url).for_history("run-1"), strategy).run())
    assert [row[0] for row in strategy.calls] == ["start", "tick", "fill", "stop"]
    assert all(method == "GET" for method, *_ in stub.requests)


def test_runner_history_delivers_each_fill_before_the_equity_sample_it_produced(stub):
    # As /api/account/equity reports a fill: a mark before it, then the sample the fill
    # produced, at the fill's own time and naming it. Its attempt tells reused ids apart.
    later = TIME.replace("14:00:00", "14:05:00")
    original = stub.respond
    def respond(method, target, headers, body):
        status, value = original(method, target, headers, body)
        if "/fills" in target:
            value["fills"] = [{"id": "2", "attempt": 1, "time": later}, {"id": "1", "attempt": 1, "time": TIME},
                              {"id": "9", "time": TIME}]
        if "/equity" in target:
            value["samples"] = [{"time": TIME, "attempt": 1, "fill": None, "equity": "100000.00"},
                                {"time": TIME, "attempt": 1, "fill": "1", "equity": "99990.00"},
                                {"time": later, "attempt": 1, "fill": None, "equity": "99980.00"},
                                {"time": later, "attempt": 1, "fill": "2", "equity": "99970.00"},
                                {"time": later, "attempt": 2, "fill": "1", "equity": "99960.00"}]
        return status, value
    stub.respond = respond
    strategy = Recorder()
    asyncio.run(Runner(Client(stub.url).for_history("run-1"), strategy).run())
    seen = [(row[0], row[1]["equity"]["equity"] if row[0] == "tick" else row[1]["id"])
            for row in strategy.calls if row[0] in ("tick", "fill")]
    # Fill 9 names no sample (an older server's), so it follows the samples at its time.
    assert seen == [("tick", "100000.00"), ("fill", "1"), ("tick", "99990.00"), ("fill", "9"),
                    ("tick", "99980.00"), ("fill", "2"), ("tick", "99970.00"), ("tick", "99960.00")]


def test_a_burst_of_events_between_drains_does_not_end_the_stream(stub, monkeypatch):
    consumed = 0
    async def source(*args, **kwargs):
        nonlocal consumed
        # Far more than the wake-up queue holds, all before the loop next drains it.
        for number in range(1000):
            consumed += 1
            yield {"type": "fill", "seq": number}
    monkeypatch.setattr("openport.bot.events", source)
    class Slow(Recorder):
        async def on_tick(self, tick):
            await asyncio.sleep(0.05)
            self.calls.append(("tick", tick))
    strategy = Slow()
    runner = Runner(Client(stub.url), strategy, poll_interval=0.01)
    asyncio.run(runner.run(max_ticks=3))
    assert runner.event_error is None
    assert consumed == 1000
    assert len([c for c in strategy.calls if c[0] == "tick"]) == 3
    assert strategy.calls[-1] == ("stop",)


def test_hook_failure_still_runs_cleanup(stub):
    class Broken(Recorder):
        def on_start(self): raise RuntimeError("synthetic failure")
    strategy = Broken()
    with pytest.raises(RuntimeError, match="synthetic failure"):
        asyncio.run(Runner(Client(stub.url), strategy, use_events=False).run(max_ticks=1))
    assert strategy.calls == [("stop",)]


def test_event_wakeup_and_disconnect_fall_back_to_rest(stub, monkeypatch):
    from openport.stream import Event
    from test_stream import EVENT
    async def source(*args, **kwargs):
        yield Event.parse(EVENT)
        raise OSError("synthetic disconnect")
    monkeypatch.setattr("openport.bot.events", source)
    strategy = Recorder()
    runner = Runner(Client(stub.url), strategy, poll_interval=0.001)
    asyncio.run(runner.run(max_ticks=2))
    assert isinstance(runner.event_error, OSError)
    assert len([c for c in strategy.calls if c[0] == "tick"]) == 2
    assert strategy.calls[-1] == ("stop",)
