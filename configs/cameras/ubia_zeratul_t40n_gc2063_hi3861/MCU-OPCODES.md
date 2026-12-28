# UBIA Zeratul — MCU (ttyS2) protocol & opcode table

> **SPROSTOWANIE (2026-12-28):** obrot i pochylenie NIE ida przez MCU na ttyS2. To dwa silniki krokowe
> na GPIO procesora (fabryczny `t40_motor.ko`, `/dev/motor`): pan 109 111 110 108, tilt 107 112 105 106,
> zakres 3200 x 1200 polkrokow. MCU obsluguje zasilanie i wybudzanie; 0xDC to typ wybudzenia, nie ruch,
> nie wysylac. Opisy ruchu glowicy przez MCU ponizej sa bledne.

Reverse-engineered statically from stock `/bin/ubia_first` (MIPS, stripped) — 2026-12-27.

## Frame format (SoC <-> pan/tilt MCU, /dev/ttyS2)
```
7B  LEN  OPCODE  [DATA ...]  CHK
```
- `7B` = SOF ('{'). Written by the sender, not the per-command builders.
- `LEN` = total frame length in bytes (incl. SOF and CHK).
- `OPCODE` = command id (see table).
- `CHK` = last byte, chosen so **XOR of all frame bytes == 0xFF**
  (i.e. `CHK = 0xFF XOR (XOR of bytes[0..LEN-2])` ; code: XOR of payload then bitwise NOT).
- MCU ACKs commands with byte **0x55**.
- Confirmed in two routines: checksum fn @0x4678f0, finalizer/sender @0x463128.
  Sender special-cases OPCODE==0x90.

## Control chain (manual PTZ)
cloud/app P4P cmd -> `UBIA_PTZ_ManualCtrl` @0x4308f4 (jump table on P4P msg-id, speed->0..100%)
-> `move_axis_speed` @0x42fce8 (a0=axis 0=pan/1=tilt, a1=signed speed; direction = sign)
-> posts app event via @0x731300 (event id 9=pan,10=tilt,4=stop; payload=speed)
-> event handler -> builds MCU frame -> @0x463128 -> ttyS2.
NOTE: @0x731300 is a resolved library/RTOS stub (jump via ptr @0x742120), i.e. the app's
generic event framework — so the exact manual-jog opcode+payload is NOT cleanly recoverable
by static analysis; best pinned empirically (see "To finish").

## SoC -> MCU command opcodes (decoded from the 34 frame builders)
Payload = bytes between OPCODE and CHK. `const`=literal, `var`=runtime value.

| OPCODE | LEN | payload                         | notes / likely meaning            |
|--------|-----|---------------------------------|-----------------------------------|
| 0x84   | 5   | 1 byte                          | ?                                 |
| 0x86   | 7   | bool, (secs/60), (secs%60)      | TIME / timer config (min:sec)     |
| 0x88   | 5   | 1 byte var                      | ?                                 |
| 0x8A   | 5   | 1 byte var                      | ?                                 |
| 0x8C   | 4   | —                               | ?                                 |
| 0x90   | 6   | 00, state byte, 00              | SET-STATE (sender special-cases)  |
| 0x96   | 4   | —                               | ? (two builders)                  |
| 0x9A   | 4   | —                               | ?                                 |
| 0xA0   | 5   | 1 byte                          | ?                                 |
| 0xA2   | 5/6 | 1–2 bytes                       | ?                                 |
| 0xAA   | 13  | 55 magic + fields, trailing 11  | big config/calibration            |
| 0xB0   | 5   | 1 byte                          | ?                                 |
| 0xC0   | 5   | 1 byte                          | ?                                 |
| 0xC4   | 5   | 1 byte                          | ?                                 |
| 0xC6   | 5   | 1 byte                          | ?                                 |
| 0xCC   | 6   | var byte                        | ?                                 |
| 0xDC   | 8   | mode a0/a1, saved X=0x29b,Y=0x29c| GOTO / preset position (8 callers)|
| 0xDF   | 4   | —                               | ?                                 |
| 0xE2   | 4   | 00                              | HEARTBEAT (confirmed in capture)  |
| 0xEE   | 5   | 01 00                           | SETUP (confirmed in capture)      |

## MCU -> SoC replies (from live UART capture)
| OPCODE | example                     | meaning            |
|--------|-----------------------------|--------------------|
| 0x93   | 7B 08 93 81 BB 6A 00 4F     | position report    |
| 0x94   | —                           | reset / homing     |
| 0x95   | —                           | reset ack          |
| 0x9D   | —                           | sensor report      |
| 0xE2/E3| —                           | heartbeat          |
| (byte) | 0x55                        | command ACK        |

## Zoom / focus = SEPARATE controller on /dev/ttyS3
Frame starts with STX 0x02: `02 CMD ...`. App logs `af lens send=02,..`.
Known: AF_CMD_ZOOM_POS_MAX=761, ZOOM_RATIO_MAX=96 ("x10"), GET_LENS_STATE=0x01, GET_SW_VER=0x60.
Poll cmds seen: 62/53/57/61/64.

## To finish (exact manual move L/R/U/D + zoom opcodes)
Two options, since the app is dead (iOS update) and the jog path runs through the event framework:
1. **Controlled live test** on the running cam: craft valid frames (format+checksum known) and
   send to /dev/ttyS2, watch 0x93 position replies to confirm movement. Start from the opcodes
   above (try the single-byte-payload ones: 0x88/0x8A/0x8C, 0xC0/0xC4/0xC6) with tiny values.
   RISK: moves the head; UART pads are in the moving head and can rip out — tiny jogs only, user go-ahead.
2. **Defer to thingino bring-up**: experiment freely once our own firmware drives ttyS2.

## Live ttyS2 test on stock (2026-12-27) — outcome
- Injection WRITES work: `printf '\173\004\342\142' > /dev/ttyS2` sends exactly 4 bytes, rc=0.
  Heartbeat confirmed live: MCU sends 7B 04 E3 63, SoC replies 7B 04 E2 62 (~31s). Checksum rule holds.
- At REST the MCU sends NO 0x93 position reports — they appear only during movement (good move detector).
- Probed safe LEN5 1-byte opcodes 0x88,0x8A,0xA0,0xA2,0xB0,0xC0,0xC4,0xC6,0xCC,0x84 (each nudge 01 then
  stop 00, contiguous) + injected the firmware's own EE setup frame (7B 05 EE 01 00 6E): NO movement,
  NO visible MCU reply. INCONCLUSIVE — stock holds the bus: `ubia_watchdog`(pid659) respawns
  `ubia_first`(pid661), which owns /dev/ttyS2 and consumes any 0x55 ACK before it hits the log.
- Clean test needs EXCLUSIVE ttyS2 (pause watchdog 659 + kill ubia_first 661) — risks a hw-watchdog
  reboot after ~30-60s. Deferred by user decision.
- PLAN: find exact manual-jog + zoom opcodes during THINGINO bring-up, where we own ttyS2 exclusively:
  open ttyS2 raw, send candidate 7B LEN OP .. CHK, READ replies directly (0x55 ack, 0x93 position),
  probe systematically & safely (watch 0x93 before committing to motion; avoid LEN8 goto-absolute first).
  Scripts saved: ttys2_test.py, ttys2_probe.py (Mac-side, drive stock console); reuse the frame/checksum
  helpers for the thingino ttyS2 driver.
