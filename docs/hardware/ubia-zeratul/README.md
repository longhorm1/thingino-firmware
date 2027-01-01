# UBIA / UBox "Zeratul" solar PTZ camera without the cloud

Polska wersja: [README.pl.md](README.pl.md)

This guide frees a battery/solar camera that only works with the **UBox** app
from its cloud. Afterwards it runs [thingino](https://thingino.com), gives you
RTSP and ONVIF in your own network, records to its card and works with Home
Assistant, including sleep on battery and wake-up by the motion sensor.

- [Is it my camera?](#is-it-my-camera)
- [What works](#what-works)
- [Before you start](#before-you-start)
- [Step 1: serial cable and login](#step-1-serial-cable-and-login)
- [Step 2: back up the stock firmware](#step-2-back-up-the-stock-firmware)
- [Step 3: write the new firmware](#step-3-write-the-new-firmware)
- [Step 4: Wi-Fi and first login](#step-4-wi-fi-and-first-login)
- [Step 5: following people (optional)](#step-5-following-people-optional)
- [Step 6: Home Assistant](#step-6-home-assistant)
- [Step 7: power saving](#step-7-power-saving)
- [Updating](#updating)
- [When something goes wrong](#when-something-goes-wrong)
- [Building it yourself](#building-it-yourself)

How the parts of the camera talk to each other is in [PROTOCOL.md](PROTOCOL.md).

## Is it my camera?

| Part | What it is |
|---|---|
| App / cloud | UBox, UBIA (ubianet) |
| Host name on the serial console | `Zeratul` |
| Processor | Ingenic T40N, stock kernel Linux 4.4.94 |
| Flash | 16 MB SPI NOR |
| Sensors | two GalaxyCore GC2063, 1080p: one behind a moving zoom lens, one fixed wide lens |
| Wi-Fi | HiSilicon Hi3861L on SDIO, with its own firmware |
| Power | battery, solar panel or USB; a small power controller (MCU) on a serial port |
| Other | pan and tilt motors, PIR motion sensor, white and infrared light, microphone, speaker, SD slot |

The look of the case proves nothing, since the same case is sold with other
electronics. Check the processor and the Wi-Fi chip in step 1. **With other
parts, do not write this image.** All of this was worked out on a single camera;
other revisions may exist.

## What works

Used every day on that one camera:

- both lenses at the same time over RTSP, 1920x1080 at 15 fps each
- pan, tilt, optical zoom and autofocus over ONVIF and from the web page
- white light, infrared, day/night filters
- listening through the microphone
- recording of both lenses to the SD card, with a page to play the recordings
- battery level, external power and card space in Home Assistant
- following a person with the head and the zoom (needs [files from your own backup](#step-5-following-people-optional))
- sleep on battery, wake-up by the motion sensor or from Home Assistant

Not finished or not tested:

- **The release image as a whole.** The camera above runs an older image from this
  repository plus the same programs copied on top. Check the notes of the release
  for whether the image has been tried since.
- Talking through the speaker: the speaker works, a real conversation was not tried.
- A whole night on battery, and winter.
- Only 2 of the 6 infrared LEDs of the moving lens light up.
- The setup page over Wi-Fi of other thingino cameras does not work on this
  one. Wi-Fi is set up with a file on the SD card or over the serial cable.
- The recordings page and the Home Assistant card are in Polish.

## Before you start

You need:

- a USB serial adapter for **3.3 V** (CP2102 or similar), three thin wires, a soldering iron
- a microSD card, formatted as **FAT32** (not exFAT)
- external power for the camera for the whole time, not just the battery
- a computer with a terminal program and a card reader

> [!CAUTION]
> - The stock firmware and the UBox app are gone afterwards. The way back is
>   the backup of step 2. **Do not skip it**: every camera has its own keys in there.
> - A power cut while writing leaves a camera that no longer starts. Then only a
>   flash programmer with a clip on the chip helps.
> - This opens the case, and the warranty is gone. You do it at your own risk.
> - The serial pads are in the **moving head**. The head turns by itself at the
>   first start of the new firmware and tears off wires. Remove them in time, see step 3.
> - Do not let the UBox app update the camera beforehand. A newer firmware may
>   have closed the way in.

## Step 1: serial cable and login

1. Open the head and find the serial pads next to the processor. Connect
   `GND` to `GND`, `TX` of the adapter to `RX` of the camera and `RX` to `TX`.
   **Do not connect the 3.3 V or 5 V pin of the adapter.**
2. Open the port with 115200 baud, 8N1:

   ```bash
   screen /dev/ttyUSB0 115200
   ```

   (on a Mac `/dev/cu.usbserial-…`, on Windows PuTTY with the COM port)
3. Copy [`hold-stock.sh`](hold-stock.sh), [`backup-stock.sh`](backup-stock.sh) and
   [`flash-from-stock.sh`](flash-from-stock.sh) to the SD card, from the release or
   from this folder.
4. Put the card in, plug the camera in, and wait for text. Press Enter and log in
   as `root` with the password `root`. The program keeps printing to the
   console; just type on.
5. The stock system may restart every few minutes. This stops its programs and keeps the
   camera on until you cut the power:

   ```sh
   sh /media/sd/hold-stock.sh
   ```

   Then the console is quiet, too.
6. Check that it is the right camera:

   ```sh
   uname -r; cat /proc/mtd; lsmod; mount
   ```

   You should see kernel `4.4.94`, a partition of size `01000000` (the whole chip,
   `mtd11` here), the module `hichannel` (the Hi3861L), and the card on `/media/sd`.

If the camera restarts before you are done, start again at point 4.

## Step 2: back up the stock firmware

1. On the serial console:

   ```sh
   sh /media/sd/backup-stock.sh
   ```

   It reads the chip, writes `stock-backup.bin` (16 MB) and compares both. Go
   on only after `BACKUP OK`.
2. Copy `stock-backup.bin` and `stock-backup.bin.md5` to your computer and
   to a second place. Leave them on the card too, the next step asks for them.

> [!WARNING]
> Never publish this file. It contains the password of your Wi-Fi in plain text
> and the cloud ID of your camera.

## Step 3: write the new firmware

The stock boot loader cannot be stopped from the serial console, so the image is
written from the running stock system. That works because it runs from RAM.

1. Download from the [releases page](https://github.com/longhorm1/thingino-firmware/releases)
   of this repository, from the newest release that is named *UBIA Zeratul*:
   `thingino.bin` and `thingino.bin.md5`. Copy both to the SD card.
2. Also create a file `uenv.txt` on the card with the name and the password of
   your 2.4 GHz network (plain text, UTF-8, nothing else in it):

   ```
   wlan_ssid=NameOfTheNetwork
   wlan_pass=PasswordOfTheNetwork
   ```

3. Card into the camera, external power on, log in on the serial console.
4. Check first. This changes nothing:

   ```sh
   sh /media/sd/flash-from-stock.sh check
   ```

   It must say `CHECK OK`. It refuses if the image is damaged, if the chip has
   another size, or if there is no good backup on the card.
5. Now for real:

   ```sh
   sh /media/sd/flash-from-stock.sh write
   ```

   After `Writing in the background` the serial cable is no longer needed.
   **Take the wires off the camera now**: at the first start the head turns to
   its stops in all directions. A loose wire on `RX` can also stop the new boot
   loader, because it takes noise for a key press.
6. **Do not cut the power.** Writing takes a few minutes, then the camera restarts by itself.
   The first start takes longer than the later ones, give it 5 minutes.

Afterwards `flash.log` on the card says how it went. The last line of a good one is
`FLASH OK, restarting`.

## Step 4: Wi-Fi and first login

1. The camera reads `uenv.txt` from the card and joins your network. Look up its
   address in your router; the name starts with `ing-ubia-zeratul-`. Give it a
   fixed address there, you will need it.
2. Open `https://ADDRESS` in the browser. The certificate is self-made, so the
   browser warns. Log in as `root` with the password `root`.
3. **Change the password right away**, the camera has an open door until then. Over
   SSH (`ssh root@ADDRESS`) it asks for a new one at the first login.
4. Set your time zone in the settings.
5. Delete `uenv.txt` from the card, the password of your network is in there.

No network after 5 minutes? A ping proves nothing here, because the Wi-Fi chip
answers it alone even if the camera hangs. If the web page does not open
either, connect the serial cable (hold the head, it may turn), log in as `root`
/ `root` and set the network by hand:

```sh
wlan configure 'NameOfTheNetwork' 'PasswordOfTheNetwork'
cat /tmp/hi3861_status
```

After some seconds the second command must show `STATE=CONNECTED`. Only 2.4 GHz works.

The addresses of the pictures. User and password for RTSP and ONVIF are both `thingino`
at first; change them in the web page, too:

| Address | Picture |
|---|---|
| `rtsp://ADDRESS/ch0` | moving lens, 1080p |
| `rtsp://ADDRESS/ch1` | moving lens, small |
| `rtsp://ADDRESS/ch2` | fixed lens, 1080p |
| `rtsp://ADDRESS/ch3` | fixed lens, small |
| `https://ADDRESS/nagrania.html` | recordings on the card |

Recording starts by itself as soon as there is a FAT32 card and the clock is
right. The oldest recordings are deleted when the card gets full.

If the camera hangs upside down and the picture is wrong for you, turn it in the image settings.

## Step 5: following people (optional)

The detector that finds people belongs to the maker of the camera and must not be
handed out. It is in your own backup, though. On a computer with `squashfs-tools`:

```bash
unsquashfs -d stock -o 8126464 stock-backup.bin lib/libvenus.so lib/libpersonDet_inf.so lib/person_det_2M.bin
```

```bash
scp -O stock/lib/libvenus.so stock/lib/libpersonDet_inf.so stock/lib/person_det_2M.bin root@ADDRESS:/usr/lib/ubia/
```

Restart the camera. Everything else works without these files. Without them,
"follow people" shows an error, and sleep relies on the motion sensor alone.

If the fixed lens does not answer, following goes on with the moving lens alone. It then notices only
people in its own picture, and when it loses one it turns once the way that person went
and goes home after 15 seconds instead of a minute.

## Step 6: Home Assistant

**Picture and control.** Add the integration *ONVIF* with the address of the
camera, port 80, and the ONVIF user and password (see step 4). You get two cameras: profile 0 is
the moving lens, profile 1 the fixed one.

Everything the camera can do is available as an ONVIF preset, so it works with
other software too:

| Preset | What it does |
|---|---|
| 0 | go to the home position |
| 98 | save the current position and zoom as home |
| 90 / 91 | white light on or off / off |
| 92 / 93 / 94 | night mode automatic / on / off |
| 95 / 96 / 97 | best quality for the moving lens / the fixed lens / back to normal |
| 99 / 100 / 101 | turning speed slow / medium / fast |
| 102 / 103 | follow people on / off |
| 104 / 105 | power saving on / off |
| 106 | learn the focus of the whole range, or stop that |

```yaml
action: onvif.ptz
target: { entity_id: camera.CAMERA_profile_0 }
data: { move_mode: GotoPreset, preset: PresetToken_90, speed: 0.5 }
```

**Focus.** The camera remembers where the picture was sharp, for every place it has looked at
and every zoom, and goes straight there next time; only a short correction follows. Preset 106
(on the card: *Naucz ostrości od nowa*) visits the whole range and learns it at once. That takes
about twenty minutes, by day, with the head turning and zooming by itself; turning it by
hand stops it. Repeat it when the camera has been moved. The list is in `/etc/ubia-focus.map`.

**Battery, card and buttons.** The files are in [home-assistant/](home-assistant/):

1. `ubia_camera.yaml` goes to `config/packages/`. Change the two marked values. The first
   lines say what `configuration.yaml` needs.
2. The folder [`ubia_standby`](../../../package/hi3861-ubia/home-assistant/ubia_standby)
   goes to `config/custom_components/`. It is only needed for power saving; without it,
   delete the block `ubia_standby:` from the file.
3. `kamera-ptz-card.js` goes to `config/www/`. Add `/local/kamera-ptz-card.js?v=1`
   under *Settings → Dashboards → Resources* as a JavaScript module.
4. Restart Home Assistant, then paste `dashboard.yaml` as a view and put in your entities.
5. Tell the camera where to report, over SSH:

   ```sh
   echo 'URL=http://HOME-ASSISTANT:8123/api/webhook/THE-ID-YOU-MADE-UP' >/etc/ubia-battery.conf
   chmod 600 /etc/ubia-battery.conf
   /etc/init.d/S62ubia-battery restart
   ```

Within a minute the battery shows up. The browser gives its microphone only to
pages opened over HTTPS.

## Step 7: power saving

With power saving on, the camera sleeps on battery while nothing happens. The motion
sensor wakes it, it records both lenses, and about a minute after the last motion it
sleeps again. With external power it stays awake, unless that power does not keep the
battery up, like the solar panel in winter. The camera notices that within about 35
minutes and then sleeps as on battery until a charger or the sun makes up for it.

While it sleeps, only the Wi-Fi chip is on, and that chip insists on a
server to report to. Without one it restarts the camera within half a minute.
`ubia_standby` plays that server inside Home Assistant.

> [!IMPORTANT]
> The server needs a **second address**, not the one of Home Assistant. Once the chip
> knows the server, it keeps all packets from that address for itself, and
> Home Assistant could not open the picture any more. Pick a free address outside of the
> DHCP range. `ubia_standby` adds it to the network card by itself. It listens on
> port 443 there. In Docker, Home Assistant needs the host network for that.

Put that address in `ubia_camera.yaml` and in the camera, then switch it on:

```sh
echo 'SERVER=192.0.2.10' >/etc/ubia-eco.conf
/etc/init.d/S64ubia-eco on
```

(`192.0.2.10` is an example.) Later you use the button on the card or preset 104.

Measured on the one camera:

| | |
|---|---|
| recording starts after motion | about 9 s after the camera switches on |
| network after motion | about 5 s |
| state in Home Assistant after motion | about 17 s |
| waking it from Home Assistant | 56 and 73 s |
| goes back to sleep | about 60 s after the last motion |

Somebody who watches the live picture keeps the camera awake for up to 10 minutes. A
faster way to wake it from the network was not found.

## Updating

Everything you set is kept in the camera, so an update has to replace only the
system. Kernel and system must come from the **same** build. The way that was used here
is `flashcp` of both parts from RAM over SSH, which is easy to get wrong.

Simple and complete, but **it erases all settings**: copy the new `thingino.bin` to a FAT32 card
under the name `autoupdate-full.bin`, make sure there is no
`autoupdate-full.done` on it, and restart the camera with external power on. Then
continue with step 4. Take a `uenv.txt` along on the card. (This is the usual way of thingino. On this camera it has not been tried.)

## When something goes wrong

| What you see | Why, and what helps |
|---|---|
| `flash.log` says `WRITING FAILED` | Leave the power on. The system still runs from RAM; log in on the serial console and repeat the `flashcp` line of the log. |
| Camera does not start, the console stops at `=>` | Something on the `RX` pad looked like a key press. Take the wire off, or type `boot`. To prevent it: `echo 'bootdelay -2' >/tmp/e; fw_setenv -s /tmp/e`. After that the console can no longer stop the boot; a card with `uenv.txt` and the line `bootdelay=1` can. |
| Starts, but is broken | Card with `autoupdate-full.bin` as under [Updating](#updating). |
| No output on the console at all | Boot loader damaged. Write the image or your backup with a programmer (CH341A, 3.3 V) and a clip. |
| Ping works, web page does not | The Wi-Fi chip answers alone. Cut the power for 10 s. |
| Restarts every 5 minutes | The power controller got no answer. `hi3861-ubia` must be running: `pidof hi3861-ubia`. |
| No Wi-Fi after a restart | Restart with `reboot`, which goes through the power controller. |
| Wrong time | The Wi-Fi chip swallows NTP answers. The camera takes the time over HTTP and needs internet access for it, or set it by hand. |
| No picture after saving video settings | With two lenses the video can start only once per boot, so the camera restarts itself. Wait a minute. |
| No picture from the fixed lens, log says "the fixed lens does not answer" | The sensor is silent on i2c3: check its ribbon cable, with the battery off. Until then the camera works with the moving lens alone and tries both again at every start. |
| Purple picture for seconds | Lost lines of the moving lens. `S32ubia-csi` cures it; check that it ran. |
| Camera does not sleep | External power, somebody watching, or no server: `cat /run/ubia-eco.state /tmp/hi3861_status`, `logread \| grep -i eco` |

**Back to the stock firmware:** copy your `stock-backup.bin` to a FAT32 card as
`autoupdate-full.bin` and restart. The boot loader writes it over the whole
chip. This should work the same way as an update, but nobody has tried it on this camera. A
programmer always works.

## Building it yourself

The board is `ubia_zeratul_t40n_gc2063_hi3861`, the branch is `zeratul`.

- On GitHub: fork the repository, open *Actions → firmware-stable → Run workflow*, branch
  `zeratul`, board list `ubia_zeratul_t40n_gc2063_hi3861`, runner `x86_64`, skip the
  release. It takes about 20 minutes.
- On your own Linux machine: see [docs/build](../../build/).

Where things are:

| Folder | What |
|---|---|
| `configs/cameras/ubia_zeratul_t40n_gc2063_hi3861` | pins, sensors, device tree |
| `package/hi3861-ubia` | Wi-Fi, power controller, sleep, clock, `ubia_standby` |
| `package/ubia-lens` | zoom, focus, head, lights, recording, following people, power saving |
| `package/wifi-hi3861l`, `package/all-patches/linux/4.4.94/t40` | driver of the Wi-Fi chip and the SDIO fixes |

## Thanks

To [thingino](https://github.com/themactep/thingino-firmware) and the
[Ingenic SDK](https://github.com/thingino/ingenic-sdk) packaging, and to jake5253 for the
[Hi3861L driver](https://github.com/jake5253/thingino-hi3861) that the Wi-Fi here is built on.

UBox and UBIA are names of their owners. This project has nothing to do with them.
