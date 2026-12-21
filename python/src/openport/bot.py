# Copyright (c) 2026 OpenPort contributors. MIT License.
"""Small async strategy lifecycle for paper accounts, replay and saved history."""
from __future__ import annotations

import asyncio
import inspect
import time
from datetime import datetime, timezone
from http.client import HTTPException
from urllib.parse import urlsplit, urlunsplit

from .client import Client
from .stream import events


_NEVER = float("-inf")
# Seconds from a bar's time to its end. A daily bar runs from 09:30 to 16:00; an early close
# is not known here.
_SPANS = {"1m": 60, "5m": 300, "15m": 900, "30m": 1800, "1h": 3600, "1d": 23400}


def _seconds(timestamp: str | None) -> float:
    """Unix seconds of an API timestamp (UTC), to the second."""
    return datetime.fromisoformat(timestamp[:19]).replace(tzinfo=timezone.utc).timestamp() if timestamp else _NEVER


class Strategy:
    """Override any hook, synchronously or asynchronously. All hooks run in order.

    client is assigned before on_start. Preview orders and use stable client order
    IDs in your strategy; the runner never places orders on your behalf.
    """
    client: Client

    def on_start(self):
        pass

    def on_tick(self, tick: dict):
        pass

    def on_bar(self, symbol: str, bar: dict):
        pass

    def on_fill(self, fill: dict):
        pass

    def on_stop(self):
        pass


class Runner:
    def __init__(self, client: Client, strategy: Strategy, *, symbols: tuple[str, ...] = (),
                 interval: str = "1m", poll_interval: float = 1, use_events: bool = True,
                 read_retries: int = 30):
        if poll_interval <= 0:
            raise ValueError("poll_interval must be positive")
        if read_retries < 0:
            raise ValueError("read_retries must be nonnegative")
        self.client = client
        self.strategy = strategy
        self.strategy.client = client
        self.symbols = symbols
        self.interval = interval
        self.poll_interval = poll_interval
        self.use_events = use_events
        self.read_retries = read_retries
        self.event_error: Exception | None = None
        self._stop = asyncio.Event()
        self._seen_fills: set[str] = set()
        # Per symbol, the newest bar time not to deliver: closed before the start, or delivered.
        self._bars: dict[str, float] = {}
        # Per symbol, the newest bar at the start, when the feed's clock had already passed its end.
        self._quiet: dict[str, float] = {}
        self._events: asyncio.Queue = asyncio.Queue(maxsize=256)

    def stop(self):
        """Request a graceful stop after the active hook."""
        self._stop.set()

    async def _hook(self, name, *args):
        result = getattr(self.strategy, name)(*args)
        if inspect.isawaitable(result):
            await result

    async def _read(self, method, *args, **kwargs):
        # A dropped or refused connection is retried with the client's backoff, read_retries
        # times at most: about a minute, enough for openportd to restart. Only reads come
        # through here; a command a hook sends is never repeated.
        for attempt in range(self.read_retries + 1):
            try:
                return await asyncio.to_thread(method, *args, **kwargs)
            except (OSError, HTTPException):
                if attempt == self.read_retries or self._stop.is_set():
                    raise
                await asyncio.sleep(self.client._retry_delay(None, attempt))

    async def _candles(self, symbol):
        return (await self._read(self.client.candles, symbol, self.interval))["bars"]

    async def _start_times(self):
        """The market time each symbol's data had reached, and the feed's own clock: the
        computer's less the delay. A replay's clock counts as market time, since its data is
        settled through it; a simulated market keeps its own time, so it has no other clock."""
        status = await self._read(self.client.status)
        reached = {item["symbol"]: _seconds(item.get("as_of")) for item in status["underlyings"]}
        if self.client._prefix == "/api/replay":
            replay = (await self._read(self.client.list_replays)).get("replay") or {}
            settled = _seconds(replay.get("settled_through"))
            return {symbol: max(market, settled) for symbol, market in reached.items()}, _NEVER
        provider = status["provider"]
        return reached, _NEVER if provider.get("simulated") else time.time() - provider["delay_seconds"]

    async def _prime_bars(self, symbol, market, clock):
        # Bars a newer bar has already closed are history, and so is any that had ended by
        # market time (by the feed's clock, before the symbol's first data). The newest may
        # still be open, so it is delivered once a bar follows it; before any bar, every bar
        # that closes is new. Bar times are whole seconds, so one second earlier sorts just
        # before the newest.
        bars = await self._candles(symbol)
        span = _SPANS.get(self.interval, float("inf"))
        if bars and bars[-1]["t"] + span <= clock:
            self._quiet[symbol] = bars[-1]["t"]
        ended = (clock if market == _NEVER else market) - span
        if len(bars) > 1:
            return max(bars[-2]["t"], ended)
        return max(bars[0]["t"] - 1, ended) if bars else ended

    def _was_over(self, symbol, bar, following):
        # The feed's clock had passed this bar's end at the start, though its data had not.
        # A bar that follows directly says the data was only late, and the bar closed after
        # the start; one after a gap, such as the night, that the feed had gone quiet.
        return self._quiet.get(symbol) == bar["t"] and following["t"] > bar["t"] + _SPANS[self.interval]

    async def _fill(self, fill):
        key = str(fill.get("attempt", "")) + ":" + str(fill["id"])
        if key not in self._seen_fills:
            self._seen_fills.add(key)
            await self._hook("on_fill", fill)

    async def _stream(self):
        parts = urlsplit(self.client.base_url)
        url = urlunsplit(("wss" if parts.scheme == "https" else "ws", parts.netloc,
                          parts.path + "/ws/events", "", ""))
        source = "replay" if self.client._prefix == "/api/replay" else "live"
        try:
            async for event in events(url, token=self.client.token, account=self.client.account_id, source=source):
                # An event only wakes reconciliation, which reads every fill over REST. A
                # burst the loop has not drained yet drops wake-ups, never the stream.
                if not self._events.full():
                    self._events.put_nowait(event)
        except Exception as error:
            self.event_error = error

    async def _history(self):
        fills = (await self._read(self.client.fills))["fills"]
        equity = await self._read(self.client.equity)
        samples = equity.get("samples", [])
        # The equity sample a fill produced carries the fill's time and names it in
        # "fill", with its attempt. It already includes the fill, so the fill comes just
        # before it, as live; other samples at that time are marks from before the fill.
        marked: dict[tuple[str, object], int] = {}
        for index, point in enumerate(samples):
            if point.get("fill") is not None:
                marked.setdefault((str(point["fill"]), point.get("attempt")), index)
        # Sorted by (time, sample, fill before its sample, order read). Missing timestamps
        # remain missing; do not assign wall time to saved data.
        timeline = [((point.get("time") or "", index, 1, 0), False, point) for index, point in enumerate(samples)]
        for order, fill in enumerate(fills):
            index = marked.get((str(fill["id"]), fill.get("attempt")))
            if index is None and fill.get("attempt") is None:
                # Older servers send a fill without its attempt.
                index = next((at for (name, _attempt), at in marked.items() if name == str(fill["id"])), None)
            if index is None:
                # No sample of its own: after the samples at its time.
                timeline.append(((fill.get("time") or "", len(samples), 0, order), True, fill))
            else:
                timeline.append(((samples[index].get("time") or "", index, 0, order), True, fill))
        for _key, is_fill, row in sorted(timeline, key=lambda entry: entry[0]):
            if self._stop.is_set():
                break
            if is_fill:
                await self._fill(row)
            else:
                await self._hook("on_tick", {"type": "history_tick", "simulated": True, "equity": row})

    async def run(self, *, max_ticks: int | None = None):
        """Run until stop/cancellation/max_ticks. History runs finish after recorded rows.

        Live/replay starts prime existing fills and bars before on_start, then deliver
        new fills once per run, and each bar that closes after the start once a newer
        bar proves it closed, including bars a hook's replay step closed before the
        first poll, but no bar that had already ended at the start, as yesterday's last
        had before today's open. No missing bars or quotes are synthesized. A paused replay
        produces no new bars.
        """
        if max_ticks is not None and max_ticks < 1:
            raise ValueError("max_ticks must be positive")
        stream = None
        history = self.client._prefix.startswith("/api/replay/history/")
        try:
            if not history:
                self._seen_fills = {str(fill.get("attempt", "")) + ":" + str(fill["id"]) for fill in (await self._read(self.client.fills))["fills"]}
                reached, clock = await self._start_times() if self.symbols else ({}, _NEVER)
                for symbol in self.symbols:
                    self._bars[symbol] = await self._prime_bars(symbol, reached.get(symbol, _NEVER), clock)
                if self.use_events:
                    stream = asyncio.create_task(self._stream())
            await self._hook("on_start")
            if history:
                await self._history()
                return
            count = 0
            while not self._stop.is_set():
                tick = await self._read(self.client.status)
                await self._hook("on_tick", tick)
                # Reconcile full REST fills, preserving quote evidence and avoiding
                # duplicate callbacks when a socket event and a poll see the same fill.
                while not self._events.empty():
                    self._events.get_nowait()
                for fill in reversed((await self._read(self.client.fills))["fills"]):
                    await self._fill(fill)
                for symbol in self.symbols:
                    bars = await self._candles(symbol)
                    for bar, following in zip(bars, bars[1:]):
                        if bar["t"] > self._bars[symbol]:
                            self._bars[symbol] = bar["t"]
                            if not self._was_over(symbol, bar, following):
                                await self._hook("on_bar", symbol, bar)
                count += 1
                if max_ticks is not None and count >= max_ticks:
                    break
                # A socket event wakes reconciliation immediately, polling is the fallback.
                waiters = [asyncio.create_task(self._events.get()), asyncio.create_task(self._stop.wait())]
                try:
                    await asyncio.wait(waiters, timeout=self.poll_interval, return_when=asyncio.FIRST_COMPLETED)
                finally:
                    for waiter in waiters:
                        waiter.cancel()
                    await asyncio.gather(*waiters, return_exceptions=True)
        finally:
            if stream:
                stream.cancel()
                await asyncio.gather(stream, return_exceptions=True)
            await self._hook("on_stop")


async def run(strategy: Strategy, client: Client, *, max_ticks: int | None = None, **settings):
    """Convenience entry point; asyncio.run(run(MyStrategy(), client))."""
    await Runner(client, strategy, **settings).run(max_ticks=max_ticks)
