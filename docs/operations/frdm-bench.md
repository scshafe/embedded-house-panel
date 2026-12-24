<!-- @canonical frdm-bench-operations -->

# The Bench Tier: the Panel on the Vendor Image, Every Day

**Status (2026-12-23):** B1 validated privately; B2 installed in real-motion
mode. The owner opened an app by touch, returned Home and opened another.
The installed app reached automatic deep suspend and woke on PIR. Resume
clock retries avoided a supervisor restart, but the display recovered late.
The clock-readiness delay still needs diagnosis.

[ADR 0014](../decisions/0014-run-a-bench-tier-on-the-vendor-image.md)
accepts this tier. Nothing it records is gate evidence: every record says
`bench_not_gate_evidence`, and it runs the vendor's 6.18 kernel.

## What it is

The project's services run from `/opt/house-panel` on NXP's vendor image.
systemd starts them at boot, with weston off. The owner gets:
- the clock in the configured time zone;
- day and night from the configured location;
- the vocabulary cards;
- the Report button;
- music, once the Spotify sign-in is done;
- optional real-PIR presence, inactivity deep suspend and motion wake.

| Service | Runs as | Needs |
|---|---|---|
| `bhp-bench-prepare` (once per start) | root | `/etc/house-panel/bench.json` |
| `bhp-bench-pir`: the simulated PIR device, simulated mode only | root | |
| `bhp-bench-presence`: the awake hours, simulated mode only | root | |
| `bhp-bench-supervisor` | root (owns the backlight) | |
| `bhp-bench-broker`: the microphone array | 1103 | |
| `bhp-bench-reporter`: bug reports | 1106 | `reporter.json`, then the tailnet |
| `bhp-bench-music` | 1105 | `music.json` and the Spotify sign-in |
| `bhp-bench-uploader`: voice-lab | 1107 | `voice-lab.json`, then the tailnet |
| `bhp-bench-ui` | 1102 | |

**Restarts.** Every service restarts on exit, waiting from 2 s up to 2 min.
With a reporter, an exit becomes a restart report to the inbox.

**Presence.** Existing configurations default to `presence_mode: simulated`:
- The panel counts as present during the awake hours (06:30 to 23:00 by
  default).
- At any other time, a touch lights it for `touch_presence_seconds` (300 by
  default).
- When nobody is present, the backlight goes off. Suspend stays disabled.

With `presence_mode: motion`:
- The supervisor resolves the real PIR by its exact configured input name,
  requires wake capability, reads real switch state, and drains real motion
  events. It never hard-codes an event number or substitutes the simulator.
- `inactivity_seconds` (provisional default 300) is the **total** monotonic
  deadline from the last motion or touch, including process startup. It does
  not add a second grace interval: policy grace is zero. Touch timestamps are
  retained after release and through presentation waits, and motion resets the
  same deadline. `awake` and `touch_presence_seconds` are rejected in this mode.
- After the deadline, capture closure completes and `wakeup_count` is captured
  before the first activity veto. After RTC arming, another live check includes
  maintenance and bounded queued touch/PIR evidence. Only the same snapshot is
  written back before deep `mem`. Late activity vetoes with an error, cleans
  only the owned alarm, and does not claim a real suspend or resume.
- The RTC guard refuses a pre-existing alarm, compares its owned expiry before
  clearing, preserves a different alarm, and treats fired/empty as safe.
  `rtc_fallback_seconds` defaults to 3600. RTC or unattributed wake inhibits
  further suspend until new motion is observed. The panel stays dark after RTC
  recovery until real activity and a trusted clock permit presentation. Maintenance keeps
  acquiring the real sensor and never hides failures.
- `wakeup_count` closes the kernel-side wake-event race where supported. A
  platform without it still has a small userspace activity race; the adapter
  logs that limitation rather than blocking indefinitely or claiming a perfect
  guarantee. Sensor, RTC, capture or power failures keep the OS awake.
- Motion observations remain `bench_not_gate_evidence`, not production
  defaults. The board profile is unchanged.

**Day and night.** These come from the supervisor's solar calculation at the
configured location, so the panel turns red after sunset.

**Weather** (ADR 0015). The UI fetches the day's forecast from Open-Meteo and
may determine an approximate location from its public address, as the owner
already accepted. B1 latitude/longitude values are never supplied to weather
or any other external service.
- **State:** settings and the last forecast stay in
  `/opt/house-panel/state/weather`.
- **The menu:** a tap on the forecast on the day bar opens the existing units,
  sunrise/sunset and place interface.
- **Day and night** still follow `bench.json`'s location locally, not the
  weather place.

## What it writes on the board

Exactly what ADR 0014 allows:
- **`/opt/house-panel/`:**
  - `releases/<id>/` and the `current` and `previous` links;
  - `install.json`, which records weston's state before the first install;
  - `state/`: each service's directory, owned by its UID.
- **`/etc/house-panel/`:** the configuration. You write it, or the agent
  writes it from values you give.
- **The units:** `/etc/systemd/system/bhp-bench-*.service` and
  `bhp-bench.target`. weston's units are disabled and masked.
- **Runtime directories:** `/run/house-panel` and `/run/bhp-sim`, which
  vanish at power-off.

**Never:**
- a package;
- a user database entry (services use bare UIDs through `setpriv`);
- `/etc/localtime`, sshd, `authorized_keys`, U-Boot or the boot partition.

## Owner steps

### 1. Close the root console (before any token goes on the board)

On the vendor image root has an empty password, so the serial console and
`tty1` give a root shell (2026-11-10,
`hardware_tests/results/frdm/bench-survey-20261110/`). sshd already takes
keys only.

Set a root password yourself, so that no agent ever sees it. On the serial
console, or over ssh with your own key, run `passwd`:

```sh
ssh -t root@192.168.50.15 passwd
```

Keep the password with your other device credentials; it is the console's
only way in now. Then tell the agent "console closed". It checks, read-only,
that root's password field is no longer empty, and it never reads the field
itself.

### 2. The bench configuration

`/etc/house-panel/bench.json`:
- **`latitude` and `longitude`:** two decimals are enough, about 1 km.
- **`timezone`:** an IANA name.
- **`rotation`:** `"180"`, as mounted.
- **`awake`:** optional, the hours the panel counts as present.
- **`touch_presence_seconds`:** optional, 1 to 3600, simulated mode only.
- **`presence_mode`:** optional, `simulated` (default) or `motion`.
- **`inactivity_seconds`:** motion only, 30 to 3600; provisional default 300.
- **`rtc_fallback_seconds`:** motion only, 30 to 3600; default 3600.
- **`suspend_retry_backoff_seconds`:** motion only, 10 to 300; default 60.

Either give the agent the five values, or run this from the PC with yours:

```sh
ssh root@192.168.50.15 'install -d -m 755 /etc/house-panel && cat > /etc/house-panel/bench.json' <<'EOF'
{"latitude": 00.00, "longitude": 00.00, "timezone": "America/Chicago", "rotation": "180",
 "awake": {"from": "06:30", "to": "23:00"}, "touch_presence_seconds": 300}
EOF
```

For motion mode, omit `awake` and `touch_presence_seconds` and add, for
example, `"presence_mode": "motion", "inactivity_seconds": 300,
"rtc_fallback_seconds": 3600, "suspend_retry_backoff_seconds": 60` to the same
private file. These are provisional bench settings, not production defaults.

The file names the house's location, so it never enters Git. Until it
exists and is valid, `install` refuses with `BENCH.CONFIG_MISSING` or
`BENCH.CONFIG_INVALID.<FIELD>` before it changes anything, so weston is
never turned off for a bench that cannot start.

### 3. The tailnet (approved; the key is yours)

Enrolment needs `tailscale` on the board, and the vendor image has none.
ADR 0014 allows only the project's own files. Placing the official static
Tailscale `1.102.2` (ADR 0010's pin and hash) in `/opt/house-panel` is
therefore your decision.

Once that is settled, you mint the auth key with the panel's one tag and
enter it on the board yourself. The agent never handles it. After that,
`reporter.json` (`{"inbox_url": "https://<PC>:8743"}`), the live vocabulary
study and voice-lab can be turned on.

### 4. Optional services

- **Music:** follow [spotify-owner-setup.md](spotify-owner-setup.md).
  - Part 1 is done (2026-11-10), and the agent wrote `music.json` on the
    board with the app's client ID and the speaker's Connect name,
    "Bathroom". Neither is secret.
  - Until Parts 2–3 put the token on the panel, which must wait for owner
    step 1, the music surface shows "signed out".
- **Voice-lab:** `voice-lab.json`, as for the demo (no credential), and the
  sign-in of issue #23.
- **Live vocabulary:** `vocabulary-panel.env` (no credential; ADR 0010).

### 5. Real-motion proof before the first install

In a coordinated owner session, stage `bench_board.py` under `/tmp` and run:

```sh
python3 -I /tmp/bhp-bench-motion/bench_board.py verify-motion 30
```

Stay clear initially and wait for the `motion_listening` cue, then walk past
the sensor and allow the assertion to release. The command resolves the real
input dynamically and writes a bounded proof only under `/run/house-panel`.
One ordered assertion followed by release, at least two IRQ edges, and an
advancing RTC completes immediately instead of waiting for the full window.
Each edge must finish with its own `SYN_REPORT`. A timeout cannot complete a
frame. A release before an assertion or `SYN_DROPPED` fails the check. The listening
window may be up to 24 hours with bounded memory; disconnects,
partial events, missing edges, or an inactive RTC never pass. It does not grab
the input, use
the simulator, suspend, or change persistent configuration.

`install` refuses motion mode without fresh proof for the current boot. The
first `prepare` stores that vendor-tier proof under `/opt/house-panel/state`;
later boots check current hardware health and the stored proof without asking
for another walk. Reinstalling or switching releases requires fresh proof.
A failed proof leaves Weston and the existing installation unchanged.

## Commands (from the PC)

```sh
set -a; . ./config/device.env; set +a
scripts/deploy/frdm_bench.sh build --execute     # cross-builds .build/frdm-bench-bundle.tar.gz
scripts/deploy/frdm_bench.sh install --execute   # verify, unpack, swap, (re)start
scripts/deploy/frdm_bench.sh status --execute
scripts/deploy/frdm_bench.sh logs ui --execute   # or prepare, supervisor, broker, reporter, music, ...
scripts/deploy/frdm_bench.sh rollback --execute  # back to the previous release
scripts/deploy/frdm_bench.sh uninstall --execute # units and releases go, state stays, weston returns
scripts/deploy/frdm_bench.sh uninstall --purge --execute  # and /opt/house-panel/state too
```

Without `--execute`, each command prints its plan. `build` needs the vendor
sysroot (`scripts/build/frdm_vendor_sysroot.sh --execute`).

Each board command keeps its record under
`hardware_tests/results/frdm/bench-<UTC>/`.

### Maintenance while retaining SSH

As root on the board, create `/run/house-panel/maintenance-awake` with `touch`.
The next supervisor poll treats this as present while still draining and
checking the real sensor, so the application and SSH stay awake for maintenance
and sensor failures remain visible. Remove the file to restore normal motion
policy. This runtime file disappears
on reboot and changes no OS power setting, systemd unit or persistent config.
Its transitions are logged without environment contents.

For the automatic idle test, wait for the owner's explicit go-ahead. With the
hold still active, check SSH recovery, RTC alarm clearance and app health.
Record baseline IRQ, suspend and restart counters. Observe PIR passively and
watch for a new `touch_commit` from the running UI after listener readiness.
The supervisor exclusively owns touch; do not open another touchscreen reader.
Cue the owner to tap an app tile and step away. Record only event types and times.
Require a fresh UI touch commit and subsequent healthy supervisor cycles before releasing
only the runtime hold while activity is fresh. Otherwise leave the hold on.
The hold itself counts as presence, so a lit panel alone cannot confirm input.

Time the full 300 seconds from the last activity, restarting on new activity,
not from removal of the hold. Let the supervisor suspend automatically. After
sleep, cue a walk-by and verify PIR wake attribution, suspend counter changes,
alarm cleanup, SSH recovery and a lit, committed presentation without a service
restart. Distinguish kernel wake from display recovery and check touch again.
Keep observations in ignored PC results. This test needs neither another
installation proof nor a manual suspend.

For diagnostics, inspect `systemctl status bhp-bench.target` and the bounded
service logs. `PANEL_SUPERVISOR.RTC_*` reports alarm protection/readback,
`PANEL_SUPERVISOR.WAKE_*` reports wake attribution or recovery hold, and
`PANEL_SUPERVISOR.EVDEV_*` reports real-input/event failures. Do not paste
private configuration or raw environment files into a report.

### Passive resume clock diagnosis

For a separately coordinated normal cycle, start only while the panel is
known awake with normal idle policy active. Pipe
`scripts/deploy/frdm_bench/observe_resume_clock.py` to `python3 -IBu -`
over the existing authorized SSH path without keepalives. Redirect output
to a new private file under ignored `hardware_tests/results/` on the PC.
No installation, hold, input listener or power command is needed. Let the
panel idle, then walk past once after the display goes dark. Do not probe
while asleep. The observer waits up to 30 minutes of awake time for one
suspend, then samples recovery for up to two minutes.

Compare kernel clock flags, synchronization notices, supervisor clock success,
backlight and first committed lit frame relative to the kernel resume journal
entry. The first sample can lag resume by a quarter second plus scheduling;
subsequent samples are about a tenth of a second apart. Service activity or
source selection does not prove synchronization. Missing fields are unknown.
The RTC has whole-second resolution; elapsed-time differences are continuity
diagnostics only, never an alternative trust source. A committed frame does
not establish what was visible: ask the owner to confirm the correct display.

### What `install` checks

1. The tarball's SHA-256, computed on the PC.
2. Every file against `SHA256SUMS`: no extra file, no link, no path outside
   the release.
3. That the installer in the bundle is the one running.
4. That each binary is aarch64 and its libraries resolve with `ldd`.
5. In motion mode, exact-name input/wake/IRQ health, alarm-free RTC and a fresh
   current-boot motion proof, all before Weston is touched.

Only then does it swap `current`, keeping the release before it as
`previous`.

### After changing `/etc/house-panel`

Run `ssh root@192.168.50.15 systemctl restart bhp-bench.target`. That runs
`prepare` again.

## Undoing it

- **`uninstall`** stops and removes the bench and gives weston back as it
  was. `/etc/house-panel` stays. It does not parse B1, so malformed B1 cannot
  block removal or weston restoration. Optional services retain their
  `ConditionPathExists` guards. The stop-aware supervisor suppresses a new
  suspend during shutdown, and the RTC decorator clears only an alarm it owns.
- **`--purge`** also removes the tokens, queues and stored motion proof under
  `state/`; the next motion install then requires a new proof.
- **The factory backup** (`docs/operations/frdm-bringup.md`) restores the
  whole eMMC.
