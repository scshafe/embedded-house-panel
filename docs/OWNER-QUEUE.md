<!-- @canonical owner-queue -->

# Owner Queue

Every step that waits on the owner, in one place. Each row says what it
unblocks, what to do, and where the full procedure lives. Agents keep this page
current: a plan or record that adds or finishes an owner step changes this page
in the same PR, and does not keep its own list.

**Updated 2026-12-07** from `main` at `360f1fe`.

How to read it:
- **Order** within a section is by what each step unlocks, most first.
- **Prereq** names another row by its number.
- A **command** runs on the PC unless it says otherwise. `board` means a root
  shell on the board, over ssh or the serial console.
- Long procedures stay in their source document. This page links them rather
  than copying them, so there is one copy to keep right.

## 1. The next sitting at the board

These need the owner physically at the board. Doing them in this order in one
sitting is the plan agreed on 2026-12-06 (comment on #104).

| # | Step | Unblocks | What to do | Prereq | Source |
|---|---|---|---|---|---|
| S1 | **Bring the board's network back** | Every ssh step, the bench, the tailnet | Check the Ethernet cable on the `eth1` jack (next to USB-A). Both ports have shown no carrier since the 2026-12-06 boot. If the address is no longer `192.168.50.15`, the agent's host grant has to move with it. | none | [bring-up](operations/frdm-bringup.md), "Arrival status" |
| S2 | **Timed PIR capture (ARRIVAL-11)** | The PIR profile values (ARRIVAL-14), the project device tree | About 3 minutes. Wait for the agent's `CAPTURE-STARTED`; stay still about 30 s; walk past two or three times. The agent runs the gate script and restarts the live view. | none (works over serial) | [#104 comment](https://github.com/scshafe/embedded-house-panel/pull/104#issuecomment-7452920821), part (a) |
| S3 | **Wiring photo (ARRIVAL-10)** | The PIR record | Photograph the three J18 wires. Also say whether the board was off while wiring the new PIR, and whether OUT was metered first. | none | [bring-up](operations/frdm-bringup.md), ARRIVAL-10 |
| S4 | **Make the PIR permanent: writes 1 to 3** | A PIR that survives a reboot; wake from the PIR | Approved in principle 2026-12-06; give the go-ahead at the board. (1) one new file on the boot partition, (2) one trial boot with `setenv fdtfile imx8mp-frdm-bhp-panel.dtb` and no `saveenv`, wave at the sensor, (3) `saveenv` only if the trial is good. Two reboots; be ready to power-cycle if the panel stays dark. | S2 | [#104 comment](https://github.com/scshafe/embedded-house-panel/pull/104#issuecomment-7452920821), part (b) |
| S5 | **Close the root console** | Any token or tailnet key on the board (ADR 0014) | Set a root password the agent never sees, then tell the agent "console closed". Command: `ssh -t root@192.168.50.15 passwd` (or `passwd` on the serial console). | none | [bench guide](operations/frdm-bench.md), step 1 |
| S6 | **Microphone array check (FRDM-GATE-AUDIO)** | `AUDIO_CAPTURE_DEVICE` | Speak near the array while the agent runs `frdm_mic_capture.sh --duration-seconds 5 --source array`. The first run was silent. | none | `.claude/plans/2026-10-19-voice-take-capture.md` Step 4 |
| S7 | **Weather check on the panel** | Closing the weather plan | The agent starts the demo with the live source; the owner makes the six checks listed in the plan. | S1 | `.claude/plans/2026-10-18-daily-weather-and-sun-times.md` Step 7 |

## 2. The bench tier (ADR 0014)

The bench runs the project's services on the vendor image, started at boot.
Its install is written and merged but has never run on the board.

| # | Step | Unblocks | What to do | Prereq | Source |
|---|---|---|---|---|---|
| B1 | **Bench configuration** | The bench install | Give the agent the five values (latitude, longitude, time zone, `rotation` `"180"`, optional awake hours and touch hold), or write `/etc/house-panel/bench.json` yourself with the command in the guide. It names the house's location, so it never enters Git. | S1 | [bench guide](operations/frdm-bench.md), step 2 |
| B2 | **Go-ahead for the bench install** | A panel that runs every day and survives a power-cycle | Say go. The agent runs `scripts/deploy/frdm_bench.sh build --execute` and `install --execute`. It writes `/opt/house-panel`, `/etc/systemd/system/bhp-bench-*` and turns weston off (uninstall restores it). | S1, B1 | [bench guide](operations/frdm-bench.md), "Commands" |
| B3 | **Decide where Tailscale lives on the bench** | Tailnet enrolment, so bug reports, live vocabulary and voice-lab | The official static `1.102.2` archive under `/opt/house-panel`, or no tailnet on the bench. ADR 0014 allows only the project's own files there. | none | [bench guide](operations/frdm-bench.md), step 3 |
| B4 | **Enrol the board in the tailnet** | Bug reports reaching the inbox, live vocabulary, voice-lab | Mint a one-off auth key with `tag:house-panel` and run the enrolment commands. Only after S5. | S5, B3, S1 | [bring-up](operations/frdm-bringup.md), "Tailnet identity" |
| B5 | **Tailnet grant for the inbox** | Bug reports reaching the PC | In the tailnet policy: `tag:house-panel` may reach the PC on TCP 8743, and nothing else on the PC. Not recorded as done. | none | [inbox setup](operations/bug-report-inbox-setup.md), section 7 |

## 3. Accounts and sign-ins

| # | Step | Unblocks | What to do | Prereq | Source |
|---|---|---|---|---|---|
| A1 | **Spotify sign-in and token (Parts 2 and 3)** | Music on the panel | Part 1 (app, client ID) is done. Part 2 signs in on the PC; Part 3 copies the token to the board in the same sitting. Then tell the agent "Spotify sign-in done". | S5, B2 | [Spotify setup](operations/spotify-owner-setup.md), Parts 2–3 |
| A2 | **Voice-lab device approval** | Keeping voice takes | Approve the first device code on a phone, and confirm the approval on the panel. | B4 | `.claude/plans/2026-10-19-voice-lab-recorder-wire.md` Step 9 |
| A3 | **Vocabulary live check** | The Lexinet release evidence | Say go, then confirm Lexinet logged a tagged-node success. | B4 | `.claude/plans/2026-10-18-vocabulary-study-on-the-board.md` Steps 5–6 |

## 4. Decisions

| # | Decision | Unblocks | Source |
|---|---|---|---|
| D1 | **IW612 firmware:** accept its licence v63 for `lf-6.12.49-2.2.0`, or re-pin to `lf-6.6.52_2.2.0` (v57, already accepted). `firmware-imx` is accepted (ADR 0016). | Wi-Fi in the project image | [ADR 0016](decisions/0016-accept-the-nxp-firmware-licence-for-the-frdm-image.md) |
| D2 | **Reserve the board's DHCP lease** in the router | A host grant that stops moving | `dev.toml` `[hardware] notes` |
| D3 | **The nine open decisions of the November review** (section 13, items 2–10): a PIR-less bring-up image, tokens behind a PC gateway, command audio to the PC, the panel as a speech caller, agenda scope, Lexinet capture, unattended board runs, the name, deleting merged branches | Ideas B2 to B15 | [#80](https://github.com/scshafe/embedded-house-panel/pull/80), `docs/research/REVIEW-AND-ENRICHMENT-2026-11.md` |
| D4 | **Agenda:** confirm the five safety clauses and `AGENDA-011` | Any agenda work | `experiments/macos_personal_companion/README.md`; README, "Decisions intentionally still open" |
| D5 | **Retire the three `archive/2026-09-30-*` branches** | A clean branch list | [Arch development](operations/arch-development.md), issue #20 |

## 5. Buy and build

| # | Step | Unblocks | Prereq | Source |
|---|---|---|---|---|
| U1 | **A USB-C PD wall supply that boots the board** (the Apple 65 W charger reset-loops U-Boot) | Running off the PC; the power gate | none | [bring-up](operations/frdm-bringup.md), "Arrival status" |
| U2 | **An inline USB-C PD meter for J2** | The power records (FRDM-GATE-POWER) | none | same |
| U3 | **Gate-board parts and the DMA45-8 speaker** | The mirror unit | none | [speaker and gate](hardware/mirror-unit-speaker-and-gate.md), "Bill of materials" |
| U4 | **Build the gate board on perfboard**, then the Step 3 bench checks | The mirror unit; KiCad layout later | U3 | same, "Build form" and "Step 3 bench checks" |
| U5 | **[Plus5 fit check](hardware/mirror-unit-print.md):** PETG templates and calipers, then print and assemble | The enclosure | none | `.claude/plans/2026-10-20-mirror-unit-fit-check-enclosure.md` Steps 5–6 |

## 6. On the PC

| # | Step | Unblocks | Source |
|---|---|---|---|
| P1 | **Install `uuu` (NXP mfgtools)** | Flashing the project image (ARRIVAL-17) and any factory restore | [factory restore](operations/frdm-factory-restore.md) |
| P2 | **Install KiCad** when the agent says the layout is due (approved 2026-11-06) | The gate board PCB | [speaker and gate](hardware/mirror-unit-speaker-and-gate.md) |

## 7. Later, once the project image exists

These follow ARRIVAL-14 and the flashing session; they are listed so nothing
is lost, not because they can start.

- **ARRIVAL-17:** flash the project image (`uuu`, boot switch `SW5`). Needs P1, D1 and the owner's go-ahead.
- **ARRIVAL-19 to -24:** the sittings on the project image (answer `yes` and `dark`, walk past for -21 and -23).
- **Wi-Fi credentials** after ARRIVAL-25.
- **Power records** in each state, with U1 and U2.
- **Mirror packaging sittings:** recording at the mirror, suspend with every part attached, mounting.

Commands for all five: [bring-up](operations/frdm-bringup.md), "Board-arrival checklist";
`.claude/plans/2026-10-11-mirror-unit-packaging.md`.

## Recently done

ARRIVAL-08 to -10 and the working replacement PIR (#101, #104); the panel
device tree made persistent (2026-10-21); ADRs 0014 to 0016; Spotify Part 1;
whisper.cpp on the PC; the host grant moved to `.15`.
