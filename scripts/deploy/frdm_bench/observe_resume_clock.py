"""One passive Linux LP64 bench observation. Run from stdin; no target files or power actions."""

import ctypes
import errno
import json
import subprocess
import sys
import time
from pathlib import Path


SUPERVISOR = 'bhp-bench-supervisor.service'
SYNC_UNITS = ('systemd-timesyncd.service', 'chronyd.service', 'chrony.service',
              'ntpd.service', 'ntp.service', 'ntpsec.service')
RTC = Path('/sys/class/rtc/rtc0/since_epoch')
SUCCESS = Path('/sys/power/suspend_stats/success')
TIME_ERROR, STA_UNSYNC, STA_CLOCKERR = 5, 0x40, 0x1000


class Timex(ctypes.Structure):
    # Native Linux LP64 struct timex. Only the zero mode and status are used.
    _fields_ = [('modes', ctypes.c_uint), ('values', ctypes.c_long * 4),
                ('status', ctypes.c_int), ('tail', ctypes.c_long * 20)]


def clock_sample(query):
    tx = Timex()  # modes=0: query only; never reuse kernel output as input.
    state = query(ctypes.byref(tx))
    if state < 0:
        code = ctypes.get_errno()
        return {'query_errno': code, 'retryable': code in (errno.EINTR, errno.EAGAIN)}
    return {'time_error': state == TIME_ERROR, 'sta_unsync': bool(tx.status & STA_UNSYNC),
            'sta_clockerr': bool(tx.status & STA_CLOCKERR)}


def snapshot(query):
    # Discard samples straddling suspend rather than diagnosing a spurious step.
    for _ in range(2):
        boot = time.clock_gettime(time.CLOCK_BOOTTIME)
        mono = time.monotonic()
        flags = clock_sample(query)
        wall, rtc = time.time(), int(RTC.read_text())
        if time.clock_gettime(time.CLOCK_BOOTTIME) - boot < 0.1:
            return mono, boot, wall, rtc, flags
    raise ValueError('inconsistent sample')


def continuity(before, after):
    mono, boot, wall, rtc = (after[i] - before[i] for i in range(4))
    return {'suspend_gap_ms': round((boot - mono) * 1000),
            'wall_minus_boot_ms': round((wall - boot) * 1000),
            'rtc_minus_boot_ms': round((rtc - boot) * 1000)}


def active_sync_units():
    # Service liveness alone says nothing about synchronization.
    result = subprocess.run(['systemctl', 'list-units', '--type=service', '--state=active',
                             '--no-legend', '--plain', '--no-pager', *SYNC_UNITS],
                            capture_output=True, text=True, timeout=5)
    if result.returncode:
        return None
    return sorted({line.split()[0] for line in result.stdout.splitlines()
                   if line.split() and line.split()[0] in SYNC_UNITS})


def journal(*args):
    output = subprocess.check_output(['journalctl', '-b', '--no-pager', '-o', 'json',
                                      '--output-fields=MESSAGE', '-n', '3000', *args], stderr=subprocess.DEVNULL,
                                     text=True, timeout=10)
    for line in output.splitlines():
        row = json.loads(line)
        message = row.get('MESSAGE')
        if isinstance(message, str):
            yield int(row['__MONOTONIC_TIMESTAMP']) / 1e6, message


def timeline(origin, records):
    """Project only closed event types and relative times. Missing evidence stays missing."""
    events = {}
    retries = 0
    causes = set()
    for ts, message in records:
        if ts < origin:
            continue
        try:
            m = json.loads(message)
        except ValueError:
            continue
        if not isinstance(m, dict):
            continue
        kind = m.get('message')
        ms = round((ts - origin) * 1000)
        if kind in ('rtc_guard_wake_observed', 'rtc_guard_recovery_wake'):
            events.setdefault('wake_report_ms', ms)
            events['pir_attributed'] = m.get('wake_source') == 'pir'
        elif kind == 'daemon_resume_clock_not_ready_retrying':
            retries += 1
            events.setdefault('first_retry_ms', ms)
            events['last_retry_ms'] = ms
            chain = str(m.get('stack_trace', ''))
            if 'SYSTEM_CLOCK_UNTRUSTED' in chain:
                causes.add('untrusted')
            elif 'SYSTEM_CLOCK_SYNCHRONIZATION_QUERY_FAILED' in chain:
                causes.add('query_failed')
            else:
                causes.add('unknown')
        elif kind == 'panel_state_recomputation_failed' and m.get('error_code') == 'PANEL_SUPERVISOR.CLOCK_READ_FAILED':
            for flag in ('time_error', 'sta_unsync', 'sta_clockerr'):
                if m.get('error_context_' + flag) == 'true':
                    causes.add(flag)
        elif kind == 'external_call_completed' and m.get('target') == 'clock' and m.get('status') == 'success':
            events.setdefault('supervisor_trusted_ms', ms)
        elif (kind == 'panel_state_recomputed' and m.get('presentation_status') == 'committed'
              and str(m.get('brightness_percent')).isdecimal() and 0 < int(m['brightness_percent']) <= 100):
            events['lit_commit_ms'] = ms
            break
    if 'wake_report_ms' in events:
        events['resume_retries'] = retries
        events['retry_causes'] = sorted(causes)
    return events


def observe(query, brightness):
    units = active_sync_units()
    baseline = int(SUCCESS.read_text())
    before = snapshot(query)
    deadline = before[0] + 1800
    print(json.dumps({'status': 'waiting_for_normal_suspend'}), flush=True)
    while time.monotonic() < deadline:
        # An ordinary monotonic sleep freezes with userspace. No wake alarms,
        # network heartbeats, input readers or journal polling during idle.
        time.sleep(0.25)
        after = snapshot(query)
        if continuity(before, after)['suspend_gap_ms'] > 500:
            break
        before = after
    else:
        return {'status': 'no_suspend_observed'}

    changes = [(after[0], after[4])]
    lit = None
    sample = after
    # Collect locally before running subprocesses to avoid delaying the first sample.
    while sample[0] - after[0] < 120:
        if sample[4] != changes[-1][1]:
            changes.append((sample[0], sample[4]))
        if int(brightness.read_text()) > 0:
            lit = time.monotonic()
            break
        time.sleep(0.1)
        sample = snapshot(query)

    time.sleep(1)  # Allow the frame completion record and PM accounting to arrive.
    if int(SUCCESS.read_text()) != baseline + 1:
        return {'status': 'ambiguous_suspend_count'}
    exits = [ts for ts, msg in journal('-k') if before[0] <= ts <= after[0] + 1 and 'PM: suspend exit' in msg]
    if len(exits) != 1:
        return {'status': 'missing_unique_resume_anchor'}
    origin = exits[0]
    result = {'status': 'observed', 'continuity': continuity(before, after),
              'before_clock': before[4], 'active_before': units, 'active_after': active_sync_units(),
              'clock_transitions': [{'ms': round((ts - origin) * 1000), **flags} for ts, flags in changes],
              'backlight_ms': None if lit is None else round((lit - origin) * 1000),
              'at_end': continuity(before, sample)}
    result.update(timeline(origin, journal('-u', SUPERVISOR)))
    # Source selection is not synchronization. Neither signal grants trust.
    sync = journal(*(arg for unit in SYNC_UNITS for arg in ('-u', unit)))
    for ts, msg in sync:
        if ts < origin:
            continue
        if msg.lower().startswith(('initial clock synchronization', 'synchronized to ')):
            result.setdefault('sync_notice_ms', round((ts - origin) * 1000))
        elif msg.lower().startswith('selected source '):
            result.setdefault('source_selected_ms', round((ts - origin) * 1000))
    return result


def main():
    if (not sys.platform.startswith('linux') or ctypes.sizeof(ctypes.c_long) != 8
            or Timex.status.offset != 40 or ctypes.sizeof(Timex) != 208):
        return {'status': 'unsupported_clock_abi'}
    query = ctypes.CDLL(None, use_errno=True).adjtimex
    query.argtypes = [ctypes.POINTER(Timex)]
    query.restype = ctypes.c_int
    paths = list(Path('/sys/class/backlight').glob('*/brightness'))
    if len(paths) != 1 or not RTC.is_file() or not SUCCESS.is_file():
        return {'status': 'missing_or_ambiguous_sources'}
    return observe(query, paths[0])


if __name__ == '__main__':
    try:
        report = main()
    except (OSError, AttributeError, ValueError, KeyError, subprocess.SubprocessError):
        report = {'status': 'observation_failed'}
    print(json.dumps(report), flush=True)
    sys.exit(0 if report['status'] == 'observed' else 1)
