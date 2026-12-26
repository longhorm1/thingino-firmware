# Port thingino: UBIA/UBox "Zeratul" (T40N + GC2063 + Hi3861L + PTZ)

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
