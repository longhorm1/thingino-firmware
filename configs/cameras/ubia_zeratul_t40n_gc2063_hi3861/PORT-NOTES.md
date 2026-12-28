# Port thingino: UBIA/UBox "Zeratul" (T40N + GC2063 + Hi3861L + PTZ)

> **SPROSTOWANIE (2026-12-28):** obrot i pochylenie NIE ida przez MCU na ttyS2. To dwa silniki krokowe
> na GPIO procesora (fabryczny `t40_motor.ko`, `/dev/motor`): pan 109 111 110 108, tilt 107 112 105 106,
> zakres 3200 x 1200 polkrokow. MCU obsluguje zasilanie i wybudzanie; 0xDC to typ wybudzenia, nie ruch,
> nie wysylac. Opisy ruchu glowicy przez MCU ponizej sa bledne.

## Sprzęt (potwierdzone z żywej kamery)
- SoC: Ingenic **T40N** (xburst2, MIPS), jądro **Linux 4.4.94** (== jądro T40 w thingino)
- Sensor: **GC2063** (1080p)
- Flash: **NOR 16 MB**
- WiFi: HiSilicon **Hi3861** na **MMC1 = 13070000.msc** (SDIO); firmware WiFi na własnej pamięci modułu (nietykane)
- SD: MMC0 = 13060000.msc
- PTZ: **pan + tilt** (stepper na GPIO) + **zoom** (silnik obiektywu), sterownik stock `t40_motor.ko` -> /dev/motor
- Inne: alarm_led.ko (IR/diody), soc-nna.ko (detekcja osoby), ir_far_led na GPIO 90

## Co się przenosi WPROST (wsparte w thingino)
- `ingenic-sdk` dla T40 na 4.4.94: ISP (tx-isp), enkoder AVPU, NNA, **motor** (CONFIG_INGENIC_MOTOR)
- `thingino-motors` + ONVIF PTZ (gpio_pan/gpio_tilt/steps/presets)
- Sensor gc2063, RTSP (prudynt), ONVIF, web UI, MQTT
- Paczki Hi3861 (z gałęzi jake5253 hi3861l): `wifi-hi3861l` (hichannel), `hi3861d` (heartbeat+creds, netlink), `hi3861-reboot`

## OTWARTY PUNKT (crux): SDIO host dla Hi3861 na T40
- Referencyjny port Hi3861 (ANRAN C2) jest dla T31 / jądro **3.10.14** / sterownik **JZMMC V12**
  (łatka `0100-t31-mmc1-pb-1bit.patch`, CONFIG_JZMMC_V12_MMC1_PB_1BIT).
- T40N używa innego hosta SDIO: **ingenic-sdhci** / `ingenic_sdhci_sdio.ko` na 4.4.94.
- ZADANIE: odtworzyć działający stockowy setup MMC1-SDIO + hichannel w jądrze 4.4.94 thingino T40.
  Mamy wszystkie oryginalne klocki: ingenic_sdhci_sdio.ko, hichannel.ko, config DT (w kopii flasha).
  To ta sama wersja jądra -> realne, ale iteracyjne (flash -> log UART -> popraw pin/reset/mode).

## TODO przed pierwszym flashem (do odczytu z kamery/sterownika)
- [ ] GPIO silników pan/tilt (4+4 piny) + steps_pan/steps_tilt -> z t40_motor.ko (hmaxstep/vmaxstep) albo /sys/module/t40_motor/parameters
- [ ] GPIO: ircut, mmc_cd (SD), i2c sda/scl, button_reset -> z kamery
- [ ] GPIO reset/WLAN_INT Hi3861 -> z hichannel.ko / DT
- [ ] Potwierdzić tryb MMC1 (1-bit?) i pinmux na T40N

## Plan buildów (GitHub Actions, darmowo)
1. Fork `themactep/thingino-firmware` -> konto **longhorm1**
2. Dodać gałąź jake5253:hi3861l jako bazę paczek Hi3861 (albo cherry-pick)
3. Wrzucić ten profil (configs/cameras-exp/ubia_zeratul_t40n_gc2063_hi3861/)
4. Odpalić workflow build dla tego BOARD -> pobrać obraz
5. Flash przez U-Boot/UART (kopia flash_all_backup.bin jako ratunek), log UART, iteracja WiFi

## Bezpieczeństwo / ratunek
- Pełna kopia: flash_all_backup.bin (16 MB, md5 1ecec0d20cd92ea497f780fb6c6f31e9)
- Dostęp ratunkowy: UART 115200 (CP2102), login root/root (stock)

## Stock reverse-engineering (from extracted files + UART boot log) — 2026-12-27

### Architecture (CRITICAL for PTZ)
- **PTZ/zoom/focus is driven by a SEPARATE MCU** (LiteOS, mcuver 1.0.1.30), NOT by
  direct SoC GPIO steppers. The T40N talks to the MCU over **UART2 = /dev/ttyS2**
  ("uart_open_1 success, fd:4"). TRANSFER_MODE=IIC env is set but the app opens ttyS2.
- Consequence: thingino's t40_motor.ko (direct st1..st4 GPIO stepper) does NOT drive
  this camera's motors. Native thingino PTZ needs an MCU serial-protocol bridge.
  Next step: on stock (we have root) sniff /dev/ttyS2 while moving PTZ in the app to
  capture the command bytes, then replicate on thingino.
- Hardware has TWO gc2063 sensors (sensor0=gc2063, sensor1=gc2063s1) but stock runs
  PRODUCT_MODE=SINGLE (second sensor idle). i2c-0 shows repeated "pio write wait
  timeout" at boot (unresponsive device on that bus).

### Env / identity (from rcS)
- hostname=Zeratul; SENSOR=gc2063; SOC_TYPE=SOC_T40N; FLASH_TYPE=NOR; TRANSFER_MODE=IIC
- /config = jffs2 on /dev/mtdblock5 (1MB, rw). zram0 16MB swap.
- Stock modules: alarm_led.ko, gpio_spi.ko, hichannel.ko, ingenic_sdhci_sdio.ko,
  jz_sfc.ko, mpsys.ko, soc-nna.ko, t40_motor.ko, grace.ko(nfs), sdhci.ko.

### PTZ parameters captured from stock (app/MCU config)
- ptz_max_step_x=3600 (pan range), ptz_max_step_y=1500 (tilt range)
- ptz_reset_done_x=1640, ptz_reset_done_y=210 (HOME/center position)
- ptz_reset_speed=100; ptz_type=4; speeds high=160 middle=80 low=40
- ptz_lr=80, ptz_ud=80, ptz_overturn=1; ptz_auto_func_en=1 (auto-tracking ON)
- auto-track: ptz_trace_step_x=300, ptz_trace_step_y=200
- link-trace: step_max_x=700 step_max_y=200, step_diff_x=-134 step_diff_y=342
- steps_mode: leftright=18 updown=28; long_focus move_val lr=15 ud=15
- zoom: main_lens_zoom_max=29, sec_lens_zoom_start=30 (dual lens)
- PirMode=3 (PIR sensor present); IR near/far LEDs; battery % via MCU

### Motor driver (t40_motor.ko) internals (if ever used in direct mode)
- 4-phase stepper per motor: motor_st1_gpio..motor_st4_gpio (H + V motors), 8-step seq
- module params: vmaxstep, hmaxstep, hmotor2vmotor (speed ratio) — all int
- ircut is dual-GPIO in kernel: GPIO_IRCUT_N + GPIO_IRCUT_P (#defines, compiled in)
- Stock uses NO flat DTB (none on flash); board config compiled into kernel.
- Exact GPIO *numbers* not in plaintext/DTB; live in kernel board data — but moot,
  since motors are behind the UART MCU, not SoC GPIO.

## Live sniff — opcodes captured so far (2026-12-27, from console self-log)
App ubia_first (pid 662) self-logs frames: `USART_Send_Data[321] mcu send=7B,..`
(pan/tilt MCU on /dev/ttyS2) and `AF_LENS_SendCmd[385] af lens send=02,..`
(zoom/focus lens on /dev/ttyS3). Capture = console @115200 (no app/phone needed).

### Pan/tilt MCU (ttyS2) — frame: 7B LEN CMD [DATA] CHK, XOR(whole)==0xFF
- 7B 04 E2 62 (SoC→) / 7B 04 E3 63 (←)   heartbeat poll + ack (~every 31s)
- 7B 05 EE 01 6E (SoC→)                   setup
- 7B 06 A2 00 01 21 (SoC→)                setup
- 7B 05 94 01 14 (SoC→) / 7B 05 95 01 15 (←)  RESET/HOMING cmd + ack (seen at boot)
- 7B 08 93 81 BB 6A 00 4F (←)             POSITION report (CMD 93; 81 BB 6A 00 = pos)
- 7B 0A 9D C1 02 0B XX 01 30 CHK (←)      periodic sensor report (XX varies)
- STILL MISSING: discrete directional move opcodes (left/right/up/down) + goto.
  Homing is MCU-autonomous (SoC only sends 94 "reset"), so reboot did NOT reveal them.

### Zoom/focus lens (ttyS3) — frame: 02 CMD ... (STX 0x02)
- named cmds decoded by app: AF_CMD_ZOOM_POS_MAX_RET=761, ZOOM_RATIO_MAX=96,
  GET_LENS_STATE=0x01, GET_SW_VER=0x60, IR cut enable; "lens zoom max is x10".
- observed: 02 65 67 00 / 02 65 70 01 09 (zoom-pos query), 02 45 47 02 00 00,
  02 37 39 00 / 02 37 3A 01 01. Discrete zoom-in/out cmd still to capture.

### How to get the missing move/zoom opcodes (app inaccessible, auto-track off by default)
Best: pull /…/ubia_first off the device (tftp to Mac 192.168.1.50; cam pings OK) and
read the opcode builder. Camera busybox is stripped (no sort/readlink/sed/head/strace),
has: cat dd logread syslogd ash tftp telnetd. Mac has tftpd + tftp client.
Alternatively inject known frame 7B 05 94 01 14 to /dev/ttyS2 to confirm shell→MCU control.

## ubia_first pulled + static RE (2026-12-27)
Pulled /bin/ubia_first (3633272 B, ELF32 MIPS LE, stripped, uClibc) off live cam via
custom python TFTP server (Mac 192.168.1.50:6900) + busybox `tftp -p`. Session scripts:
tftp_recv.py, uart2.py (marker-based, survives ULOG spam), mipslib.py (+pip capstone).
CONFIRMED: MCU checksum fn @0x4678f0 = XOR all bytes then NOT => XOR(whole frame)==0xFF.
send_mcu_frame @0x49fa34 (cmd=a0,len=a1) -> 7B,len,cmd,..,CHK; caller 0x4e115c len=4 (hb).
14 checksum callers = all builders; PTZ cluster ~0x4d5b24/5e2c/615c/6470 (opcodes dynamic);
lens(02) ~0x50bb7c/0x50c484. ManualCtrl xref 0x430cb4/0x431020.
MISSING: directional move + zoom opcodes. Finish via more disasm OR one dynamic capture.

## MCU command chain fully mapped (2026-12-27)
Chain: cloud/app P4P cmd -> UBIA_PTZ_ManualCtrl @0x4308f4 (jump table on P4P msg-id
~0x20006D00, normalizes speed to 0-100%) -> move_axis_speed @0x42fce8(axis a0, signed
speed a1; axis 0=pan,1=tilt; dir = sign of speed) -> posts msg to PTZ worker queue
(0x731300, msg type 9=pan,10=tilt,4=stop, payload=speed word) -> PTZ worker thread
-> MCU command module (0x463xxx-0x467xxx, 34 frame builders) -> MCU frame finalizer/
sender @0x463128(ctx,buf): sets buf[0]=0x7B, reads buf[1]=LEN, computes CHK=NOT(XOR
buf[1..len-1]) into last byte (checksum CONFIRMED 2nd time), writes ttyS2, waits ACK
byte 0x55. Sender SPECIAL-CASES buf[2]==0x90.
Opcodes are TEMPLATE/TABLE-driven (not inline literals): only two literal PTZ-range
opcodes in the whole module: 0x90 (@0x463214, the special-cased main cmd) and 0xE1.
=> 0x90 is the main SoC->MCU motion/position command; data bytes encode axis/dir/speed.
Known MCU replies: 0x93 position (7B 08 93 ..), 0x94 reset/0x95 ack, 0x9D sensor, E2/E3 hb.
TO FINISH exact move/zoom frames: (a) find the command TEMPLATE TABLE in .data/.rodata
(safe, no movement), or (b) controlled live test sending 7B LEN 90 <data> CHK to
/dev/ttyS2 and watch 0x93 position reports — but this MOVES the head (UART wire in the
moving head can rip out) so needs user go-ahead + gentle jogs.
