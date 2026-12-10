"""Drive the in-game race test for the three alias lock paths other than the event relay (design.md 5.2).

One trial: set ALDF_PathArm to the trial kind. The test build of the plugin starts thread B, which calls the engine for
the player: 2 = cast the alias spells (ID 38753), 3 = dispel them (ID 38754), 4 = search the alias packages
(ID 12057 -> 12721). At its hold point B starts thread A (the engine's alias add, ID 12046, on the player) and goes on
once A is inside. The plugin log says whether the two threads met and returned.

  python run_path_trials.py --kinds dispel,cast,package --rounds 10 --log <AliasLockDeadlockFix.log> --out results.tsv
  python run_path_trials.py --kinds cast --rounds 1 --expect-hang --log <AliasLockDeadlockFix.log> --out results.tsv

A dispel trial needs the ability active and a cast trial needs it gone, so the runner puts each in that state first
(Actor.DispelSpell before a cast trial; a cast trial runs first when a dispel trial finds the ability missing).
Exit code 0 when every trial matched the expectation.
"""
import argparse
import json
import sys
import time

import run_trials as rt

PATH_LOCAL = {'path_arm': 0x806, 'start_count': 0x807, 'finish_count': 0x808, 'path_effect': 0x809,
              'path_ability': 0x80A, 'path_package': 0x80B}
KIND = {'cast': 2, 'dispel': 3, 'package': 4}


def has_effect(b, ids):
    st, res = rt.papyrus(b, 'Actor', 'HasMagicEffect', '0x14', [{'form': ids['path_effect']}])
    return res.get('returned') if st == 200 and isinstance(res, dict) else None


def prepare(b, ids, kind):
    """Put the ability in the state the trial needs. Returns the state before the trial."""
    if kind == 'cast' and has_effect(b, ids):
        rt.papyrus(b, 'Actor', 'DispelSpell', '0x14', [{'form': ids['path_ability']}])
        time.sleep(0.5)
    return has_effect(b, ids)


def trial(b, ids, kind, n, expect_hang, log):
    row = {'trial': n, 'kind': kind, 't0': time.strftime('%H:%M:%S')}
    row['effect_before'] = prepare(b, ids, kind)
    starts = rt.get_global(b, ids['start_count'])
    finishes = rt.get_global(b, ids['finish_count'])
    log_at = rt.log_size(log)
    rt.papyrus(b, 'GlobalVariable', 'SetValue', ids['path_arm'], [float(KIND[kind])])
    t0 = time.time()

    done_marker = f'[test-path] B {kind} ('
    deadline = time.time() + 15
    while time.time() < deadline:
        lines = rt.log_since(log, log_at).splitlines()
        if any(done_marker in line and 'returned after' in line or 'DEADLOCK suspected' in line for line in lines):
            break
        time.sleep(0.25)
    row['ms_to_b_return'] = int((time.time() - t0) * 1000)

    alive, _ = rt.wait_alive(b, 5)
    st_ping, _ = b.tool('inspect', {'kind': 'state'}, timeout=10)
    row['main_thread_ok'] = st_ping == 200
    row['hung'] = not (alive and st_ping == 200)
    time.sleep(0.5)
    text = rt.log_since(log, log_at)
    row['met'] = '[test-path] A enters ID 12046 (B is holding)' in text and '(A entered)' in text
    row['b_returned'] = any(f'[test-path] B {kind} (' in line and 'returned after' in line for line in text.splitlines())
    row['a_returned'] = '[test-path] A fill returned' in text
    row['a_removed'] = '[test-path] A removed the test alias instance' in text
    row['deadlock_logged'] = '[test-path] DEADLOCK suspected' in text
    for line in text.splitlines():
        if '[test-path] A fill returned after' in line:
            row['a_blocked_ms'] = int(line.rsplit('after ', 1)[1].split(' ms')[0])
        if '[test-path] B package search result' in line:
            row['package'] = '0x' + line.rsplit(' ', 1)[1].strip()

    if not row['hung']:
        time.sleep(0.5)
        row['effect_after'] = has_effect(b, ids)
        row['start_delta'] = (rt.get_global(b, ids['start_count']) or 0) - (starts or 0)
        row['finish_delta'] = (rt.get_global(b, ids['finish_count']) or 0) - (finishes or 0)

    if expect_hang:
        row['ok'] = row['hung'] and row['met']
    else:
        ok = (not row['hung']) and row['met'] and row['b_returned'] and row['a_returned'] and row['a_removed'] \
            and not row['deadlock_logged']
        if kind == 'cast':
            ok = ok and row['effect_before'] is False and row['effect_after'] is True and row['start_delta'] == 1
        elif kind == 'dispel':
            ok = ok and row['effect_before'] is True and row['effect_after'] is False and row['finish_delta'] == 1
        else:
            ok = ok and row.get('package', '').upper() == ids['path_package'].upper()
        row['ok'] = ok
    return row


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--base', default='http://127.0.0.1:8920')
    ap.add_argument('--kinds', default='dispel,cast,package', help='comma-separated, run in this order each round')
    ap.add_argument('--rounds', type=int, default=10)
    ap.add_argument('--expect-hang', action='store_true')
    ap.add_argument('--out', required=True)
    ap.add_argument('--log', required=True, help="the plugin's AliasLockDeadlockFix.log")
    ap.add_argument('--pause', type=float, default=1.0)
    a = ap.parse_args()
    kinds = [k.strip() for k in a.kinds.split(',') if k.strip()]
    if any(k not in KIND for k in kinds):
        raise SystemExit(f'unknown kind in {kinds}; use {sorted(KIND)}')
    b = rt.Bench(a.base)
    if not rt.wait_alive(b, 10)[0]:
        raise SystemExit('devbench not answering')
    rt.LOCAL.update(PATH_LOCAL)
    ids = rt.form_ids(b)
    print('form ids', ids, flush=True)
    cols = ['trial', 'kind', 't0', 'effect_before', 'met', 'b_returned', 'a_returned', 'a_removed', 'a_blocked_ms',
            'deadlock_logged', 'effect_after', 'start_delta', 'finish_delta', 'package', 'ms_to_b_return',
            'main_thread_ok', 'hung', 'ok']
    rows = []
    with open(a.out, 'a', encoding='utf-8') as f:
        if f.tell() == 0:
            f.write('\t'.join(cols) + '\n')

        def record_trial(row):
            rows.append(row)
            f.write('\t'.join(str(row.get(c)) for c in cols) + '\n')
            f.flush()
            print(json.dumps(row, ensure_ascii=False), flush=True)

        n = 0
        for _ in range(a.rounds):
            for kind in kinds:
                n += 1
                if kind == 'dispel' and not a.expect_hang and has_effect(b, ids) is False:
                    print('ability missing before a dispel trial; casting it first through a cast trial', flush=True)
                    cast_row = trial(b, ids, 'cast', n, False, a.log)
                    record_trial(cast_row)
                    if cast_row['hung']:
                        break
                    n += 1
                r = trial(b, ids, kind, n, a.expect_hang, a.log)
                record_trial(r)
                if r['hung']:
                    break
                time.sleep(a.pause)
            if rows and rows[-1]['hung']:
                break
    ok = sum(1 for r in rows if r['ok'])
    hung = sum(1 for r in rows if r['hung'])
    by_kind = {k: sum(1 for r in rows if r['kind'] == k) for k in KIND}
    print(f'SUMMARY trials={len(rows)} ok={ok} hung={hung} by_kind={by_kind}')
    sys.exit(0 if ok == len(rows) else 1)


if __name__ == '__main__':
    main()
