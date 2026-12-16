#!/usr/bin/env python3
"""Bounded Game Mode or BLE-scanning A/B capture, restoring the original mode.

Requires firmware feature 11/12. No codec, volume or hearing settings are changed.
The normal audio_diagnostics.py collector remains read-only.
"""
import argparse
from contextlib import closing
import json
import sys
import time
from audio_diagnostics import (Hid, RequestRejected, Unsupported,
                               _transaction, connection_generation, sample)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--game', choices=('on', 'off'))
    mode.add_argument('--scan', choices=('on', 'off'))
    parser.add_argument('--seconds', type=int, default=60)
    parser.add_argument('--serial')
    parser.add_argument('--output', required=True)
    args = parser.parse_args()
    if not 1 <= args.seconds <= 90:
        parser.error('--seconds must be 1..90')
    with open(args.output, 'x', encoding='utf-8') as output, closing(Hid(args.serial)) as device:
        def emit(value):
            print(json.dumps(value), file=output, flush=True)

        try:
            capture(device, args, emit)
        except (Exception, KeyboardInterrupt) as error:
            emit(dict(event='incomplete', reason=str(error)))
            raise


def capture(device, args, emit):
    generation = connection_generation(device)

    def read():
        return sample(device, generation=generation)

    def setting(row):
        return bool(row['game_requested'] if args.game else row['trace']['stats']['ble_scan_requested'])

    original = read()
    if not original.get('trace') or original['audio_flags'] & 4:
        raise RuntimeError('Requires trace-capable firmware and an idle microphone')
    initial = setting(original)
    if args.scan and not initial:
        raise RuntimeError('Scanning must initially be running for this comparison')
    emit(dict(event='before', generation=generation, value=original))
    command = 4 if args.game else 12
    target = (args.game or args.scan) == 'on'
    changed = target != initial
    confirmed = False
    try:
        if changed:
            try:
                _transaction(device, bytes((command, target)), generation)
                confirmed = True
            except RequestRejected as error:
                # A device timeout or transport failure can follow a commit.
                changed = error.code in (5, 6, 8)
                raise
            except Unsupported:
                changed = False
                raise
        emit(dict(event='profile', game=args.game, scan=args.scan, time=time.time()))
        end = time.monotonic() + args.seconds
        while time.monotonic() < end:
            start = time.monotonic()
            emit(read())
            time.sleep(max(0, 1 - (time.monotonic() - start)))
    finally:
        if changed:
            pending_error = sys.exc_info()[1]
            try:
                # A lost reply can follow a successful commit. Never repeat the test
                # write, or apply the saved preference to a replacement session.
                restored = None if confirmed else read()
                if restored is None or setting(restored) == target:
                    try:
                        _transaction(device, bytes((command, initial)), generation)
                    except (TimeoutError, OSError):
                        # The restore itself may also have committed without a reply.
                        # Read once below without repeating either write.
                        pass
                    restored = read()
                if setting(restored) != initial:
                    raise RuntimeError('Original setting did not read back')
                emit(dict(event='restored', value=restored))
            except Exception as error:
                print(f'Profile restoration unverified on session {generation} ({error})', file=sys.stderr)
                if pending_error is None:
                    raise


if __name__ == '__main__':
    main()
