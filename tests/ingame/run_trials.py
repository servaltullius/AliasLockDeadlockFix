"""Drive the AliasLockDeadlockFix in-game race test through devbench's REST API.

One trial: arm ALDF_TestArm and cast ALDF_TestSpell on the player through Papyrus. The engine relays the effect's
OnMagicEffectApply to the player's aliases (ID 12050 -> 12720, thread B). The test build of the plugin holds B with
the alias array read lock, starts thread A (the engine's alias add, ID 12046, for ALDF_FillQuest's alias on the
player), and lets B continue once A is inside, which is the order recorded in the hang dumps. The plugin log tells
whether the two threads met.

  python run_trials.py --trials 20 --log <AliasLockDeadlockFix.log> --out results.tsv            # expects no hang
  python run_trials.py --trials 1 --expect-hang --log <AliasLockDeadlockFix.log> --out results.tsv

Exit code 0 when every trial matched the expectation.
"""
import argparse
import json
import sys
import time
import urllib.error
import urllib.request

PLUGIN = 'AliasLockDeadlockFixTest.esp'
LOCAL = {'arm': 0x800, 'count': 0x801, 'spell': 0x803, 'fill': 0x804, 'probe': 0x805}


class Bench:
    def __init__(self, base):
        self.base = base.rstrip('/')

    def _req(self, method, path, body=None, timeout=30):
        data = None if body is None else json.dumps(body).encode()
        req = urllib.request.Request(self.base + path, data=data, method=method,
                                     headers={'Content-Type': 'application/json'})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return r.status, json.loads(r.read() or b'null')
        except urllib.error.HTTPError as e:
            raw = e.read()
            try:
                return e.code, json.loads(raw or b'null')
            except ValueError:
                return e.code, raw.decode(errors='replace')
        except (urllib.error.URLError, TimeoutError, ConnectionError) as e:
            return None, str(e)

    def tool(self, name, args=None, timeout=30):
        body = dict(args or {})
        body.setdefault('noNotices', True)
        return self._req('POST', f'/api/tool/{name}', body, timeout)

    def health(self):
        return self._req('GET', '/api/health', timeout=5)


def form_ids(b):
    st, res = b.tool('forms', {'action': 'plugins', 'filter': 'AliasLockDeadlockFixTest'})
    if st != 200:
        raise SystemExit(f'forms plugins failed: {st} {res}')
    text = json.dumps(res)
    entry = None
    for key in ('light', 'lightPlugins', 'plugins', 'full'):
        for p in (res.get(key) or []) if isinstance(res, dict) else []:
            if isinstance(p, dict) and p.get('name', '').lower() == PLUGIN.lower():
                entry = p
    if entry is None:
        raise SystemExit(f'{PLUGIN} not loaded: {text[:400]}')
    light = entry.get('light', True)
    idx = entry.get('index', entry.get('loadOrderIndex'))
    if light:
        base = 0xFE000000 | (int(idx) << 12)
    else:
        base = int(idx) << 24
    return {k: f'0x{base | v:08X}' for k, v in LOCAL.items()}


def papyrus(b, script, function, self_form=None, args=None, timeout_ms=3000):
    body = {'action': 'call', 'script': script, 'function': function, 'timeoutMs': timeout_ms}
    if self_form:
        body['self'] = {'form': self_form}
    if args is not None:
        body['args'] = args
    return b.tool('papyrus', body, timeout=timeout_ms / 1000 + 10)


def get_global(b, fid):
    st, res = papyrus(b, 'GlobalVariable', 'GetValue', fid)
    if st == 200 and isinstance(res, dict):
        return res.get('returned')
    return None


def wait_alive(b, seconds):
    end = time.time() + seconds
    while time.time() < end:
        st, res = b.health()
        if st == 200:
            return True, res
        time.sleep(0.5)
    return False, None


def log_size(path):
    try:
        with open(path, 'rb') as f:
            f.seek(0, 2)
            return f.tell()
    except OSError:
        return 0


def log_since(path, offset):
    try:
        with open(path, 'rb') as f:
            f.seek(offset)
            return f.read().decode('utf-8', errors='replace')
    except OSError:
        return ''


def trigger_cast(b, ids):
    st, _ = papyrus(b, 'Spell', 'Cast', ids['spell'], [{'form': '0x14'}, {'form': '0x14'}], timeout_ms=300)
    return st


def trial(b, ids, n, expect_hang, log):
    row = {'trial': n, 't0': time.strftime('%H:%M:%S')}
    log_at = log_size(log)
    before = get_global(b, ids['count'])
    row['count_before'] = before
    papyrus(b, 'GlobalVariable', 'SetValue', ids['arm'], [1.0])
    row['armed'] = get_global(b, ids['arm'])
    t0 = time.time()
    row['cast_status'] = trigger_cast(b, ids)

    after = None
    deadline = time.time() + 15
    while time.time() < deadline:
        after = get_global(b, ids['count'])
        if after is not None and before is not None and after >= before + 1:
            break
        time.sleep(0.25)
    row['count_after'] = after
    row['event_delivered'] = (after is not None and before is not None and after == before + 1)
    row['ms_to_event'] = int((time.time() - t0) * 1000) if row['event_delivered'] else None

    alive, _ = wait_alive(b, 5)
    st_ping, _ = b.tool('inspect', {'kind': 'state'}, timeout=10)
    row['main_thread_ok'] = st_ping == 200
    if log:
        time.sleep(0.5)
        text = log_since(log, log_at)
        row['met'] = ('A enters ID 12046 (B is holding)' in text) and ('(A entered)' in text)
        row['b_returned'] = 'B relay returned' in text
        row['a_returned'] = 'A fill returned' in text
        row['a_removed'] = 'A removed the test alias instance' in text
        row['deadlock_logged'] = 'DEADLOCK suspected' in text
    row['hung'] = not (alive and st_ping == 200)

    if not row['hung']:
        papyrus(b, 'GlobalVariable', 'SetValue', ids['arm'], [0.0])
    if expect_hang:
        row['ok'] = row['hung'] and row.get('met', True)
    else:
        row['ok'] = ((not row['hung']) and row['event_delivered'] and row.get('met', True)
                     and row.get('b_returned', True) and row.get('a_returned', True) and row.get('a_removed', True))
    return row


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--base', default='http://127.0.0.1:8920')
    ap.add_argument('--trials', type=int, default=20)
    ap.add_argument('--expect-hang', action='store_true')
    ap.add_argument('--out', required=True)
    ap.add_argument('--log', default='', help="the plugin's AliasLockDeadlockFix.log, to read whether A and B met")
    ap.add_argument('--pause', type=float, default=1.0)
    a = ap.parse_args()
    b = Bench(a.base)
    alive, h = wait_alive(b, 10)
    if not alive:
        raise SystemExit('devbench not answering')
    ids = form_ids(b)
    print('form ids', ids, flush=True)
    st, res = papyrus(b, 'Quest', 'IsRunning', ids['probe'])
    print('probe quest running:', res, flush=True)
    cols = ['trial', 't0', 'armed', 'cast_status', 'met', 'b_returned', 'a_returned', 'a_removed',
            'deadlock_logged', 'count_before', 'count_after', 'event_delivered', 'ms_to_event',
            'main_thread_ok', 'hung', 'ok']
    rows = []
    with open(a.out, 'a', encoding='utf-8') as f:
        if f.tell() == 0:
            f.write('\t'.join(cols) + '\n')
        for n in range(1, a.trials + 1):
            r = trial(b, ids, n, a.expect_hang, a.log)
            rows.append(r)
            f.write('\t'.join(str(r.get(c)) for c in cols) + '\n')
            f.flush()
            print(json.dumps(r, ensure_ascii=False), flush=True)
            if r['hung']:
                break
            time.sleep(a.pause)
    ok = sum(1 for r in rows if r['ok'])
    hung = sum(1 for r in rows if r['hung'])
    print(f'SUMMARY trials={len(rows)} ok={ok} hung={hung} delivered={sum(1 for r in rows if r["event_delivered"])}')
    sys.exit(0 if ok == len(rows) == (a.trials if not a.expect_hang else len(rows)) else 1)


if __name__ == '__main__':
    main()
