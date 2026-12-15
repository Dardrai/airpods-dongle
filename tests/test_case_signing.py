# SPDX-License-Identifier: GPL-3.0-or-later
"""Apple signing checks use simulated HTTPS replies and UARP packets only."""
from pathlib import Path
import ssl
import sys
from threading import Event
import unittest
from unittest.mock import Mock, call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import airpods_case as case
import airpods_catalog as catalog
import airpods_uarp as uarp
from test_airpods_uarp import CaseFixture, case_image


@patch('builtins.print', new=lambda *a, **k: None)
class CaseSigningTest(unittest.TestCase):
    def setUp(self):
        https = patch.object(case.http.client, 'HTTPSConnection')
        self.open = https.start()
        self.addCleanup(https.stop)
        self.conn = self.open.return_value
        self.reply = self.conn.getresponse.return_value.__enter__.return_value
        self.reply.length = 0

    def test_preflight_sends_no_case_data(self):
        for status in (200, 204, 401, 405):
            with self.subTest(status=status):
                self.reply.status = status
                case.preflight()
                ctx = self.open.call_args.kwargs['context']
                self.open.assert_called_with('gs.apple.com', timeout=12, context=ctx)
                self.assertTrue(ctx.check_hostname)
                self.assertEqual(ssl.CERT_REQUIRED, ctx.verify_mode)
                self.assertEqual(1, len(ctx.get_ca_certs(binary_form=True)))
                self.conn.request.assert_called_with('HEAD', '/TSS/controller?action=2',
                                                     body=None, headers={'Accept-Encoding': 'identity'})
                self.reply.read1.assert_not_called()
        self.assertEqual(self.conn.close.call_count, 4)

    def test_unexpected_signing_root_stops_before_any_connection(self):
        with patch.object(case.ssl, 'PEM_cert_to_DER_cert', return_value=b'unexpected'), self.assertRaises(ssl.SSLError):
            case.preflight()
        self.open.assert_not_called()

    def test_network_errors_retry_same_request_with_bounded_delays(self):
        retired = Mock()
        retired.is_set.return_value = retired.wait.return_value = False
        self.conn.request.side_effect = [TimeoutError(), ConnectionResetError(), None]
        self.reply.status = 200
        self.reply.isclosed.return_value = False
        self.reply.read1.side_effect = [b'data', b'']
        self.assertEqual(case._post(b'<plist/>', retired), b'data')
        self.assertEqual([call(1), call(2)], retired.wait.call_args_list)
        self.assertEqual([self.conn.request.call_args] * 3, self.conn.request.call_args_list)
        self.assertEqual(3, self.conn.close.call_count)

    def test_transient_http_errors_are_limited_to_three_attempts(self):
        for status in (408, 429, 500, 502, 503, 504):
            with self.subTest(status=status), patch.object(case, 'Event') as event:
                event.return_value.is_set.return_value = event.return_value.wait.return_value = False
                self.reply.status = status
                self.open.reset_mock()
                with self.assertRaisesRegex(ConnectionError, str(status)):
                    case.preflight()
                self.assertEqual(3, self.open.call_count)
                self.assertEqual([call(1), call(2)], event.return_value.wait.call_args_list)

    def test_tls_rejection_and_invalid_ticket_are_final(self):
        self.conn.request.side_effect = ssl.SSLError()
        with self.assertRaises(ssl.SSLError):
            case.preflight()
        self.conn.request.assert_called_once()
        self.conn.request.side_effect = None
        self.reply.status = 200
        self.reply.isclosed.return_value = False
        self.reply.read1.side_effect = [b'STATUS=94&MESSAGE=REJECTED', b'']
        with self.assertRaisesRegex(RuntimeError, 'did not issue'):
            case.personalize(b'challenge', {})
        self.assertEqual(2, self.conn.request.call_count)

    def test_link_loss_retires_pending_challenge_and_prevents_retries(self):
        fixture = CaseFixture(catalog.PRO3, None)
        session = uarp.UarpSession(fixture, case_only=True)
        started = Event()
        receive = fixture.receive

        def offline(*args, **kwargs):
            started.set()
            raise TimeoutError()

        def unplug(timeout):
            if session._signing:
                self.assertTrue(started.wait(2))
                raise ConnectionError()
            return receive(timeout)

        self.conn.request.side_effect = offline
        fixture.receive = unplug
        with self.assertRaisesRegex(RuntimeError, 'transport stopped'):
            session.install(case_image(catalog.PRO3, fixture.digests), '9B47')
        with self.assertRaisesRegex(RuntimeError, 'challenge retired'):
            session._signing[1].result(timeout=2)
        self.conn.request.assert_called_once()
        self.assertFalse(fixture.writes(10))
