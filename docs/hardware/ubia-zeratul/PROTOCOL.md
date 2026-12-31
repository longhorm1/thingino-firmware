# UBIA "Zeratul": wiring and protocols

Found by watching and testing one camera. What is only assumed is marked so. The programs that speak these protocols
are the reference: `package/hi3861-ubia/files/hi3861-ubia.c` and
`package/ubia-lens/files/`. The guide for the camera is [README.md](README.md).

## Wiring

GPIO numbers count 32 per port: 0 is PA0, 32 PB0, 64 PC0, 96 PD0.

| What | Where |
|---|---|
| Moving zoom lens, GC2063 | I2C bus 1, address 0x37, reset GPIO 91 (PC27), MCLK 1, MIPI CSI0 |
| Fixed wide lens, GC2063 | I2C bus 3, address 0x37, reset GPIO 92 (PC28), MCLK 2, MIPI CSI1 |
| Wi-Fi Hi3861L | MSC1 `13070000.msc`, port C pins 8 to 13, SDIO with **1 data line**, 24 MHz, interrupt GPIO 78 (PC14) |
| SD card | MSC0 `13060000.msc`, detect PD26 (low = card in), power PD27 |
| Power controller (MCU) | UART2, `/dev/ttyS2`, 9600 baud, 8 data bits, **even parity** |
| Lens controller | UART3, `/dev/ttyS3`, PD24/PD25, 115200 8N1 |
| Console | `/dev/ttyS1`, 115200 8N1 |
| Pan motor | GPIO 109 111 110 108, 3200 half steps |
| Tilt motor | GPIO 107 112 105 106, 1200 half steps |
| White light | GPIO 84 |
| Infrared | GPIO 90 and 14 |
| IR-cut filters | day GPIO 66 and 68, night 67 and 69, a pulse of 250 ms (both lenses) |
| Speaker amplifier | GPIO 63 |

The motors hang on the processor. The power controller does **not** move the head,
although its messages look like it at first sight.

## Linux on this board

- The Hi3861L has a single data line. A host driver that ignores `bus-width = <1>`
  finds the chip, but every data transfer fails with -145 (timeout).
- The interrupt pin must be switched to interrupt mode after `request_irq`. Before it, the
  first interrupt crashes the kernel.
- A sensor driver takes one sensor per name. The second GC2063 uses the same source built
  under the name `gc206b`.
- With two sensors the video program can start only once per boot. The second start crashes in
  `csi_video_s_stream`, so a restart of the video is a restart of the camera.
- The driver picks a D-PHY settle time of 6, which is on the edge for the moving
  lens at the end of its longer cable. Lost lines shift the picture and turn it purple. 11
  to 32 work, 20 is used (`S32ubia-csi`).

## Power controller (ttyS2)

```
7B  LEN  CMD  [DATA ...]  CHK        LEN counts all bytes, the XOR of all bytes is FF
```

| Frame | Direction | Meaning |
|---|---|---|
| `7B 04 E3 63` | from MCU, every 31 s | is the processor alive? |
| `7B 04 E2 62` | to MCU | yes. Without this answer the power is cut after about 300 s |
| `7B 05 EE 01 6E` | to MCU, at start | the stock program sends it, meaning unknown |
| `7B 06 A2 00 01 21` | to MCU, after connecting | the stock program sends it, meaning unknown |
| `7B 05 94 01 14` | to MCU | power for the motion sensor; lasts until a power cut |
| `7B 06 98 00 01 1B` | to MCU | restart: power off and on again |
| `7B 04 9A 1A` | to MCU | sleep: power off for the processor, the Wi-Fi chip stays on |

> [!CAUTION]
> `96` switches the camera off. `DC` and `B8` were never tried on purpose. Do not send commands at random.

A plain `reboot` that goes around the controller leaves the Wi-Fi chip in a state where
it does not answer. All ways to restart therefore end in command 98.

## Wi-Fi chip (netlink)

The chip runs Wi-Fi, DHCP and its own TCP stack, and shares MAC and IP address with
Linux. The driver `hichannel` offers a netlink socket, protocol 28. Other Hi3861L cameras
use messages that start with 55; the firmware in this one does not understand them.

```
byte 0 type, byte 1 total length, bytes 2 and 3 zero, then fixed fields, little endian
```

| Type | Name | Notes |
|---|---|---|
| 01 | MODE_REQ, length 28 | byte 4: 2 = sleep, 10 (0A) = awake, 4 to 7 = sensitivity 0 to 3 of the motion sensor |
| 03 / 04 | CONNECT | network name, passphrase, country, device ID |
| 05 / 06 | STATUS | connected, addresses, why it woke up, time |
| 07 | ALIVE_REQ, length 1C | up to four server addresses from byte 4, report interval in seconds at 16 (hex) |
| 0C | about once a second | signal (signed, at 4), battery at 8 (16 bit, volts = value × 0.3 / 273, 3822 is a full 4.2 V), external power at 10: only yes or no, no voltage or current of the panel |
| 11 | motion sensor | while awake |
| 14 | time | the chip keeps time during sleep |
| 19 | wrong passphrase | |
| 1B | restart request | |
| 1F | SENSOR_HOURS, length 58 | when the motion sensor may report; needed once |
| 2A | DHCP result | |

- The chip has to hear from Linux within about 10 s after power-on, or it restarts the camera.
- It answers pings alone. A ping says nothing about Linux.
- It swallows UDP from port 123, so NTP does not work; the clock is set over HTTP.
- Message types for firmware updates exist. Never send them.

### Sleep

1. Unmount the card. Send ALIVE_REQ with the server, wait until the chip has logged in there.
2. MODE_REQ with 2 and the MCU command 9A, repeated every 4 s until the power goes.
3. The chip opens TCP connections to port **443** of the server, plain text, no TLS:
   `uid=<20 characters>`, later `iotalive=<uid>[bb+rr]` with battery percent and
   signal (signed) in hex. Any answer within 25 s is fine, for example `ok`.
4. Motion switches the processor on: a normal boot, STATUS says so.
5. If the server stays silent, the chip restarts itself and the camera. This is the only
   way found to wake the camera from the network.

The report interval works from 30 to 60 s. With 10 or 15 s the chip reports once and
then no more. From the login until its next restart the chip keeps all
packets from the server's address for itself, also when the camera is awake. That is why the
server needs an address that nothing else uses to reach the camera.

The device ID in `hi3861-ubia` is made up. The real one of your camera is not needed.

## Lens controller (ttyS3)

```
02  CMD  CHK  LEN  [DATA ...]        CHK = (2 + CMD + all data bytes) & FF
```

| CMD | Meaning |
|---|---|
| 45 | zoom to a position, 0 to 761, two bytes, low byte first |
| 43 / 44 | zoom out / in by steps |
| 46 / 47 | focus by steps |
| 36 | back to the start position |
| 31 | from the lens: arrived, wants sharpness values |
| 32 | sharpness value for the lens |
| 33 / 34 | focusing is done / give up |
| 53 | highest zoom position |
| 56 | from the lens while zooming: zoom ratio, 10 is 1.0x (optimistic) |
| 61 / 62 | version / state |
| 64 | IR-cut filter |

The sharpness value of the image processor is useless with a lamp in the picture.
`ubia-lens` therefore measures sharpness itself in the small video stream.

Real magnification, measured: position 100 is 1.2x, 200 1.5x, 300 1.9x, 400 2.5x.

## Stock flash chip

| Offset | What |
|---|---|
| 0x000000 | boot loader, with its environment built in; not interruptible |
| 0x054000, 0x087000 | image tuning of the two sensors, 12 bytes of header each |
| 0x0C0000 | kernel (LZO), the device tree is inside, root file system in RAM |
| 0x7C0000 | squashfs with the camera program and the person detector (`lib/`) |
| 0xE60000 | JFFS2 with the settings, among them the Wi-Fi password |
| 0xF70000 | squashfs with the spoken messages |

The factory tuning files break the auto exposure under this firmware, so it uses the
one of the related GC2053 from the SDK.
