"""Offline checks of the landing page's tape: its generator, against a stub demo server,
and the committed quotes."""
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import re
import sys
import threading
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import site_tape  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def side(bid, ask, iv=0.14, volume=10):
    return {'bid': bid, 'ask': ask, 'iv': iv, 'delta': 0.51234, 'gamma': 0.0123456, 'volume': volume}


class Server(BaseHTTPRequestHandler):
    simulated, active, calls = True, None, []

    def reply(self, value):
        body = json.dumps(value).encode()
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.calls.append(('GET', self.path))
        if self.path == '/api/replay':
            replay = type(self).active
            return self.reply({'replay': replay})
        if self.path.endswith('/summary'):
            # A Wednesday: an AM and a PM expiry on Friday, a daily, and the next two Fridays.
            return self.reply({'as_of': '2026-09-16T19:52:00.000Z', 'expiries': [
                {'id': f'{day}{settlement}', 'expiry': day, 'settlement': settlement} for day, settlement in
                [('2026-09-16', 'PM'), ('2026-09-17', 'PM'), ('2026-09-18', 'AM'), ('2026-09-18', 'PM'),
                 ('2026-09-25', 'PM'), ('2026-10-16', 'PM')]]})
        self.reply({'spot': 100.0, 'strikes': [
            {'strike': 100.0, 'call': side(1.0, 1.1), 'put': side(0.9, 1.0, volume=None)},
            {'strike': 101.0, 'call': side(0, 0.05), 'put': side(1.0, 1.1, iv=None)},
            {'strike': 400.0, 'call': side(0.1, 0.2), 'put': None}]})

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        self.calls.append(('POST', self.path, body))
        type(self).active = {'fast_forwarding': False, 'simulated': self.simulated, 'scenario': body['scenario'], 'seed': '1'}
        self.reply({'replay': self.active})

    def do_DELETE(self):
        self.calls.append(('DELETE', self.path))
        type(self).active = None
        self.reply({'replay': None})

    def log_message(self, *_):
        pass


class SiteTapeTest(unittest.TestCase):
    def setUp(self):
        Server.simulated, Server.active, Server.calls = True, None, []
        server = HTTPServer(('127.0.0.1', 0), Server)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.base = f'http://127.0.0.1:{server.server_port}'

    def test_keeps_the_quotes_near_spot_of_the_two_friday_expiries(self):
        _, chains = site_tape.record(self.base)
        self.assertEqual(list(chains), ['SPXW', 'SPY', 'QQQ'])
        self.assertEqual(chains['SPY'], {'spot': 100.0, 'quotes': [
            [expiry, 100.0, kind, bid, ask, 0.14, 0.5123, 0.01235, volume]
            for expiry in (0, 1) for kind, bid, ask, volume in (('C', 1.0, 1.1, 10), ('P', 0.9, 1.0, 0))]})
        read = [call[1] for call in Server.calls if 'SPY/chain' in call[1]]
        self.assertEqual([path.split('=')[1] for path in read], ['2026-09-18PM', '2026-09-25PM'])
        self.assertEqual(Server.calls[1][2], {'scenario': 'reversal', 'seed': 'scenario', 'start_at': '15:52', 'paused': True})
        self.assertEqual(Server.calls[-1], ('DELETE', '/api/replay'))

    def test_refuses_quotes_that_are_not_simulated(self):
        Server.simulated = False
        with self.assertRaisesRegex(SystemExit, 'only generated quotes'):
            site_tape.record(self.base)
        self.assertEqual(Server.calls[-1], ('DELETE', '/api/replay'))

    def test_leaves_a_running_replay_alone(self):
        Server.active = {'fast_forwarding': False}
        with self.assertRaisesRegex(SystemExit, 'A replay is running'):
            site_tape.record(self.base)
        self.assertEqual(Server.calls, [('GET', '/api/replay')])

    def test_the_committed_tape_is_generated_and_undated(self):
        text = (ROOT / 'site/tape-data.js').read_text(encoding='utf-8')
        comment, data = text.split('\n', 1)
        self.assertIn('Generated quotes, not market data: OpenPort’s simulated demo market', comment)
        chains = json.loads(re.fullmatch(r'window\.CHAINS = (\{.*\});\n', data).group(1))
        self.assertEqual(list(chains), ['SPXW', 'SPY', 'QQQ'])
        for root, chain in chains.items():
            with self.subTest(root=root):
                self.assertEqual(set(chain), {'spot', 'quotes'})
                self.assertEqual({q[0] for q in chain['quotes']}, {0, 1})
                self.assertTrue(all(0 < q[3] < q[4] for q in chain['quotes']))

    def test_nothing_fetches_a_provider_for_the_site(self):
        # CONTRIBUTING.md: never commit market data. Nor may a deployment publish it.
        for path in ['tools/site_tape.py', '.github/workflows/pages.yml', 'site/site.js', 'site/tape-data.js']:
            with self.subTest(path=path):
                self.assertNotRegex((ROOT / path).read_text(encoding='utf-8'), r'(?i)cboe')


if __name__ == '__main__':
    unittest.main()
