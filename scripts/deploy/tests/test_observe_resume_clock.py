"""Synthetic clock, journal and PM inputs only. Never contact a panel."""

import ctypes
import errno
import importlib.util
import json
import unittest
from pathlib import Path
from unittest import mock

SCRIPT = Path(__file__).resolve().parents[1]/'frdm_bench/observe_resume_clock.py'
SPEC = importlib.util.spec_from_file_location('observe_resume_clock', SCRIPT)
observer = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(observer)


class ResumeClockTest(unittest.TestCase):
    def test_each_query_starts_zeroed_and_distinguishes_status_from_errno(self):
        def query(pointer):
            tx = ctypes.cast(pointer, ctypes.POINTER(observer.Timex)).contents
            self.assertFalse(any(bytes(tx)))
            tx.status = 0x1040
            return 5

        for _ in range(2):
            self.assertEqual(observer.clock_sample(query),
                             {'time_error': True, 'sta_unsync': True, 'sta_clockerr': True})
        with mock.patch.object(ctypes, 'get_errno', return_value=errno.EINTR):
            self.assertEqual(observer.clock_sample(lambda _: -1),
                             {'query_errno': errno.EINTR, 'retryable': True})

    def test_continuity_compares_deltas_not_epochs_or_trust(self):
        before = (11, 100, 500, 700, {})
        after = (12, 161, 565, 759, {})
        self.assertEqual(observer.continuity(before, after),
                         {'suspend_gap_ms': 60000, 'wall_minus_boot_ms': 4000,
                          'rtc_minus_boot_ms': -2000})

    def test_freeze_mid_sample_discards_cross_boundary_readings(self):
        with (mock.patch.object(observer.time, 'clock_gettime', side_effect=[2, 62, 62.1, 62.11]),
              mock.patch.object(observer.time, 'monotonic', side_effect=[2, 2.1]),
              mock.patch.object(observer.time, 'time', side_effect=[100, 160]),
              mock.patch.object(observer, 'RTC') as rtc):
            rtc.read_text.side_effect = ['100', '160']
            sample = observer.snapshot(lambda _: 0)
        self.assertEqual(sample[:4], (2.1, 62.1, 160, 160))

    def test_no_lit_commit_or_retry_count_inferred_from_missing_evidence(self):
        records = [(2, json.dumps({'message': 'panel_state_recomputed',
                                   'presentation_status': 'committed', 'brightness_percent': '0'})),
                   (3, json.dumps({'message': 'panel_state_recomputed',
                                   'presentation_status': 'failed', 'brightness_percent': '50'}))]
        self.assertEqual(observer.timeline(1, records), {})

    def test_full_cycle_keeps_kernel_readiness_and_presentation_separate(self):
        bad = {'time_error': True, 'sta_unsync': True, 'sta_clockerr': False}
        ok = dict.fromkeys(bad, False)
        samples = [(8, 8, 100, 100, ok), (9, 9, 101, 101, ok),
                   (10.1, 70.1, 162, 162, bad), (10.2, 70.2, 162, 162, ok)]

        def records(*args):
            if '-k' in args:
                return [(2, 'PM: suspend exit'), (10, 'PM: suspend exit')]
            if observer.SUPERVISOR not in args:
                return [(10.15, 'Selected source PRIVATE'), (10.2, 'Synchronized to PRIVATE')]

            def event(ts, kind, **fields):
                return ts, json.dumps(dict(message=kind, trace_id='PRIVATE', **fields))

            return [event(9, 'panel_state_recomputed', presentation_status='committed', brightness_percent='90'),
                    event(10.01, 'rtc_guard_wake_observed', wake_source='pir'),
                    event(10.02, 'daemon_resume_clock_not_ready_retrying', stack_trace='SYSTEM_CLOCK_UNTRUSTED'),
                    event(10.3, 'external_call_completed', target='clock', status='success'),
                    event(10.4, 'panel_state_recomputed', presentation_status='committed', brightness_percent='10')]

        brightness = mock.Mock()
        brightness.read_text.side_effect = ['0', '1']
        with (mock.patch.object(observer, 'active_sync_units', return_value=[]),
              mock.patch.object(observer, 'journal', side_effect=records),
              mock.patch.object(observer, 'snapshot', side_effect=samples),
              mock.patch.object(observer, 'SUCCESS') as counter,
              mock.patch.object(observer.time, 'sleep'),
              mock.patch.object(observer.time, 'monotonic', side_effect=[8, 9, 10.45])):
            counter.read_text.side_effect = ['3', '4']
            result = observer.observe(None, brightness)
        self.assertEqual(result['clock_transitions'], [{'ms': 100, **bad}, {'ms': 200, **ok}])
        self.assertEqual(result['retry_causes'], ['untrusted'])
        self.assertEqual(result['resume_retries'], 1)
        self.assertEqual(result['source_selected_ms'], 150)
        self.assertEqual(result['sync_notice_ms'], 200)
        self.assertEqual(result['supervisor_trusted_ms'], 300)
        self.assertEqual(result['lit_commit_ms'], 400)
        self.assertEqual(result['backlight_ms'], 450)
        self.assertNotIn('PRIVATE', json.dumps(result))


if __name__ == '__main__':
    unittest.main()
