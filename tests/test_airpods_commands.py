"""Offline CLI coverage. Never open a device, contact Apple or apply firmware."""
import io
from contextlib import redirect_stderr, redirect_stdout
from datetime import datetime, timezone
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import airpods
import airpods_catalog as catalog
import airpods_update as update


class Commands(unittest.TestCase):
    def setUp(self):
        self.hid = self.patched(airpods, 'Hid')
        self.hid.return_value.get.return_value = bytes(64)
        self.att = self.patched(airpods, 'AttSettings').return_value
        self.att.firmware_fields.return_value = 'A3063', '9B47', ''
        self.out = io.StringIO()

    def patched(self, target, name):
        p = patch.object(target, name)
        self.addCleanup(p.stop)
        return p.start()

    def invoke(self, *args):
        with redirect_stdout(self.out), redirect_stderr(self.out):
            return airpods.main(list(args))

    def test_selects_live_catalog_and_only_reads_known_case_format(self):
        fetch = self.patched(catalog, 'fetch_catalog')
        latest = self.patched(catalog, 'latest_asset')
        latest.return_value.build = '9B47'
        download = self.patched(catalog, 'verify_download')
        for family in catalog.FAMILIES:
            for model in (*family.buds, family.pair_model):
                with self.subTest(model=model):
                    self.att.firmware_fields.return_value = model, '9B47', ''
                    self.att.case_firmware.reset_mock()
                    self.assertEqual(self.invoke('check-update', '--verify-download'), 0)
                    fetch.assert_called_with(family)
                    latest.assert_called_with(fetch.return_value, family)
                    download.assert_called_with(latest.return_value)
                    self.assertEqual(self.att.case_firmware.called, family == catalog.PRO3)
        fetch.reset_mock()
        self.att.firmware_fields.return_value = 'A0001', '9B47', ''
        self.assertEqual(self.invoke('check-update'), 1)
        fetch.assert_not_called()

    def test_separate_targets_and_no_implicit_install(self):
        install, verify = self.patched(update, 'install'), self.patched(update, 'verify')
        for args in ([], ['--case-only'], ['--case', '--install'], ['--install', '--verify-build', '9B47']):
            with self.assertRaises(SystemExit):
                self.invoke('update-firmware', *args)
        install.assert_not_called()
        for case in (False, True):
            args = ['update-firmware'] + (['--case-only'] if case else [])
            verify.return_value = True
            self.assertEqual(self.invoke(*args, '--verify-build', '9B47'), 0)
            verify.assert_called_with(self.hid.return_value, '9B47', case_only=case)
            install.return_value = False
            self.assertEqual(self.invoke(*args, '--install'), 3)
            install.assert_called_with(self.hid.return_value, case_only=case)
        self.assertEqual(install.call_count, 2)

    def test_full_charge_one_clock_one_transaction_and_partial_receipt(self):
        self.patched(airpods, 'read_battery_state').return_value.control_session = 9
        clock = self.patched(airpods.time, 'time_ns')
        read = self.patched(airpods.SettingsClient, 'read')
        send = self.patched(airpods, 'typed_request')
        clock.return_value = 1792683242_123456789
        read.return_value = {59: (100, 1, 1)}
        stamp = datetime.fromtimestamp(1792683242, timezone.utc).isoformat().encode('ascii')
        for reply, code in ((b'\x03', 0), (b'\x02', 3), (b'', 3), (b'\x04', 3), (TimeoutError(), 3)):
            send.reset_mock()
            send.side_effect = [reply]
            self.assertEqual(self.invoke('charge-to-full'), code)
            send.assert_called_once_with(self.hid.return_value,
                struct.pack('<BIIIH', 33, 9, 1792683242, 123456, 25) + stamp, 0)
        send.reset_mock()
        for model, build, setting, seconds in (('A3063', '9B47a', 1, 1), ('A3047', '9B47', 1, 1),
                ('A3063', '9B47', 2, 1), ('A3063', '9B47', 1, 0xffffffff - 14399)):
            self.att.firmware_fields.return_value = model, build, ''
            read.return_value = {59: (0, 1, setting)}
            clock.return_value = seconds * 1_000_000_000
            self.assertEqual(self.invoke('charge-to-full'), 1)
        send.assert_not_called()

    def test_profile_reads_use_control_role_even_without_motion(self):
        request = self.patched(airpods, 'typed_request')
        request.return_value = struct.pack('<BBHII', 1, 2, 0, 41, 42)
        role = dict(version=1, primary=2, generation=41, control_session=42)
        saved = self.patched(airpods.airpods_hearing, 'saved_diagnostics')
        saved.side_effect = lambda att, snapshot: snapshot()
        backup = self.patched(airpods.airpods_hearing, 'hearing_backup')
        backup.side_effect = lambda att, snapshot, *args, **kw: snapshot() == role
        self.assertEqual(self.invoke('saved-diagnostics'), 0)
        self.assertIn('"primary": 2', self.out.getvalue())
        self.assertEqual(self.invoke('hearing-backup', 'test.bin'), 0)
        self.assertEqual([call.args[1] for call in request.call_args_list], [b'\x22', b'\x22'])
        for primary, reserved, revision, session in ((0,0,1,1), (3,0,1,1), (2,1,1,1), (2,0,0,1), (2,0,1,0)):
            request.return_value = struct.pack('<BBHII', 1, primary, reserved, revision, session)
            self.assertEqual(self.invoke('saved-diagnostics'), 1)

    def test_help_offline(self):
        for name in ('check-update', 'update-firmware', 'saved-diagnostics', 'receiver-report', 'charge-to-full'):
            self.assertEqual(self.invoke('help', name), 0)
        self.hid.assert_not_called()
