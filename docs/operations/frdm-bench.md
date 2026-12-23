<!-- @canonical frdm-bench-operations -->

# The Bench Tier: the Panel on the Vendor Image, Every Day

**Status (2026-12-23):** bench and motion support implemented; no bench installation has run on the board.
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
- `inactivity_seconds` (provisional default 300) is the inactivity deadline.
  Real motion and touch each restart it. `awake` and
  `touch_presence_seconds` are rejected in this mode, so awake hours cannot
  keep a motion-mode panel on.
- After the deadline, the supervisor selects deep `mem` suspend on this bench,
  verifies capture closure, arms the RTC recovery guard, and suspends. Real PIR
  wake and the existing retry backoff are required before another cycle.
- The RTC guard refuses a pre-existing alarm, verifies its fresh alarm before
  suspend, and cleans only that alarm. An RTC or unattributed wake inhibits
  further suspend until new motion is observed. Sensor, RTC, capture or power
  failures keep the OS awake; they are not treated as absence.
- Motion observations remain `bench_not_gate_evidence`, not production
  defaults. The board profile is unchanged.

**Day and night.** These come from the supervisor's solar calculation at the
configured location, so the panel turns red after sunset.

**Weather.** This install uses the existing offline fixture source and keeps
its bounded state in `/opt/house-panel/state/weather`. It does not send the
house location or public IP to a forecast or geolocation service. Enabling
live weather is a separate explicit owner authorization, not a side effect of
motion mode or application installation.
- **The menu:** a tap on the forecast on the day bar opens the existing units,
  sunrise/sunset and place interface without enabling network access.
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
- **`rtc_fallback_seconds`:** motion only, 30 to 3600; default 120.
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
"rtc_fallback_seconds": 120, "suspend_retry_backoff_seconds": 60` to the same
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

Stay clear initially, then walk past the sensor and allow each assertion to
release. The command resolves the real input dynamically and writes a bounded
proof only under `/run/house-panel`. It requires real assert/release events,
IRQ progress, enabled wake and a healthy, alarm-free RTC. It does not grab the
input, use the simulator, suspend, or change persistent configuration.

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
The next supervisor poll treats this as present without consulting or
simulating the sensor, so the application and SSH stay awake for maintenance.
Remove the file to restore normal motion policy. This runtime file disappears
on reboot and changes no OS power setting, systemd unit or persistent config.
Its transitions are logged without environment contents.

For diagnostics, inspect `systemctl status bhp-bench.target` and the bounded
service logs. `PANEL_SUPERVISOR.RTC_*` reports alarm protection/readback,
`PANEL_SUPERVISOR.WAKE_*` reports wake attribution or recovery hold, and
`PANEL_SUPERVISOR.EVDEV_*` reports real-input/event failures. Do not paste
private configuration or raw environment files into a report.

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
  was. `/etc/house-panel` stays. The stop-aware supervisor suppresses a new
  suspend during shutdown, and the RTC decorator clears only an alarm it owns.
- **`--purge`** also removes the tokens, queues and stored motion proof under
  `state/`; the next motion install then requires a new proof.
- **The factory backup** (`docs/operations/frdm-bringup.md`) restores the
  whole eMMC.
