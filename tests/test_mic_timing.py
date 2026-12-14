# SPDX-License-Identifier: GPL-3.0-only
import contextlib
import io
import json
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import airpods


class MicTimingTest(unittest.TestCase):
    def invoke(self, data, expected):
        with patch.object(airpods, 'Hid') as hid, patch.object(airpods, 'typed_request', return_value=data) as tx:
            hid.return_value.get.return_value = bytes(8)+struct.pack('<I', 71)+bytes(52)
            with contextlib.redirect_stdout(io.StringIO()) as output, contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(expected, airpods.main(['mic-timing']))
            tx.assert_called_once_with(hid.return_value, b'\x20', 71)
            hid.return_value.close.assert_called_once()
            if expected == 0:
                return json.loads(output.getvalue())
            self.assertEqual('', output.getvalue())

    def test_microphone_read_never_starts_capture(self):
        vector = next(v for v in json.loads((ROOT/'protocol/vectors.json').read_text())['layouts']
                      if v['layout'] == 'mic_timing')
        result = self.invoke(bytes.fromhex(vector['hex']), 0)
        self.assertEqual(result['across_uneven'], 1)
        self.assertEqual(result['first_uneven_packet'], 3)
        self.assertEqual(result['first_uneven_ticks'], 360)
        self.assertEqual(result['within_max_ticks'], 180)
        self.assertNotIn('reserved', result)
        self.assertEqual(self.invoke(b'\x01'+bytes(143), 0)['mic_session'], 0)

    def test_rejects_malformed_snapshot(self):
        for bad in (b'', bytes(143), bytes(145), bytes(144), b'\x02'+bytes(143),
                    b'\x01\x01'+bytes(142), b'\x01\x00\x03'+bytes(141),
                    b'\x01\x00\x00\x01'+bytes(140)):
            self.invoke(bad, 1)
