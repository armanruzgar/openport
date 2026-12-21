#!/usr/bin/env python3
# Copyright (c) 2026 OpenPort contributors. MIT License.
"""Write site/tape-data.js, the generated quotes behind the landing page's tape.

Usage: openportd --provider demo --port 9240
       python3 tools/site_tape.py http://127.0.0.1:9240

Plays one of the demo market's days on that server, with the scenario's own seed, up
to the minutes the tape shows, keeps the near-the-money quotes of its two Friday
expiries, and stops the replay. The prices are openport's own simulation, never a
provider's: a server whose replay is not simulated is refused. Quotes name their expiry
0 or 1 rather than a date, and site.js reads those as the next two weekly expiries after
the visitor's day, so the page never shows one that has passed.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import time
from urllib.request import Request, urlopen

SCENARIO, START_AT = 'reversal', '15:52'
# Underlying, option root and strike band around spot.
SPECS = [('SPX', 'SPXW', 60), ('SPY', 'SPY', 6), ('QQQ', 'QQQ', 6)]


def call(base: str, path: str, method: str = 'GET', body: dict | None = None) -> dict:
    data = None if body is None else json.dumps(body).encode()
    request = Request(base + path, data=data, method=method, headers={'Content-Type': 'application/json'})
    with urlopen(request, timeout=60) as response:
        return json.load(response)


def fridays(summary: dict) -> list[str]:
    """The IDs of the first two PM expiries on Fridays after the session's own date."""
    today = summary['as_of'][:10]
    listed = [e for e in summary['expiries'] if e['expiry'] > today and e['settlement'] == 'PM'
              and time.strptime(e['expiry'], '%Y-%m-%d').tm_wday == 4]
    return [e['id'] for e in sorted(listed, key=lambda e: e['expiry'])[:2]]


def quotes(chain: dict, expiry: int, band: float) -> list[list]:
    rows = []
    for row in chain['strikes']:
        if abs(row['strike'] - chain['spot']) > band:
            continue
        for kind, side in (('C', row['call']), ('P', row['put'])):
            if not side or not side['iv'] or not side['bid'] or side['ask'] <= side['bid']:
                continue
            rows.append([expiry, row['strike'], kind, side['bid'], side['ask'], round(side['iv'], 4),
                         round(side['delta'], 4), round(side['gamma'], 5), int(side['volume'] or 0)])
    return rows


def record(base: str) -> tuple[dict, dict]:
    """The demo day's replay state and its quotes by option root."""
    if call(base, '/api/replay')['replay']:
        raise SystemExit('A replay is running on this server: use a demo server of its own')
    call(base, '/api/replay', 'POST', {'scenario': SCENARIO, 'seed': 'scenario', 'start_at': START_AT, 'paused': True})
    try:
        while (replay := call(base, '/api/replay')['replay'])['fast_forwarding']:
            time.sleep(0.5)
        if not replay['simulated']:
            raise SystemExit('Not a simulated market: only generated quotes may be published')
        chains = {}
        for symbol, root, band in SPECS:
            api = f'/api/replay/underlyings/{symbol}'
            expiries = fridays(call(base, f'{api}/summary'))
            if len(expiries) != 2:
                raise SystemExit(f'{symbol}: expected two Friday expiries, found {expiries}')
            read = [call(base, f'{api}/chain?expiry={expiry}') for expiry in expiries]
            chains[root] = {'spot': read[0]['spot'], 'quotes': [q for i, c in enumerate(read) for q in quotes(c, i, band)]}
        return replay, chains
    finally:
        call(base, '/api/replay', 'DELETE')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('url', help='a local demo server, such as http://127.0.0.1:9240')
    parser.add_argument('--out', type=Path, default=Path(__file__).resolve().parent.parent / 'site' / 'tape-data.js')
    args = parser.parse_args()
    replay, chains = record(args.url.rstrip('/'))
    for root, chain in chains.items():
        print(f"{root}: spot {chain['spot']}, {len(chain['quotes'])} quotes")
    args.out.write_text(
        '/* Generated quotes, not market data: OpenPort’s simulated demo market, scenario '
        f"{replay['scenario']}, seed {replay['seed']}, {START_AT} ET. Expiries are 0 and 1, the next two weeklies "
        'after the day the page is read; regenerate with tools/site_tape.py. */\n'
        'window.CHAINS = ' + json.dumps(chains, separators=(',', ':')) + ';\n', encoding='utf-8')


if __name__ == '__main__':
    main()
