"""Stands in for the cloud while a UBIA battery camera sleeps.

The Wi-Fi chip of the camera stays awake, logs in here (TCP 443, fixed in its
firmware) and reports twice a minute. It resets, and wakes the camera, when a
message is not answered within 25 seconds. Any answer will do.

Every message becomes the event ubia_standby_message. The service
ubia_standby.wake wakes the camera by being silent for a while: the chip gives
up and restarts everything, which takes about a minute.

From the first login until its next reset the chip keeps every packet from this
server for itself, also when the camera is awake. If Home Assistant used the
same address, it could not open the picture any more. So the option address
gives the server one of its own; it is added to the network card while this
runs, and is gone after a restart of the machine.
"""
import asyncio
import ipaddress
import logging
import re
import time

import voluptuous as vol

from homeassistant.components import network
from homeassistant.const import EVENT_HOMEASSISTANT_STOP

DOMAIN = "ubia_standby"
PORT = 443
WAKE_SILENCE = 120  # seconds
MESSAGE = re.compile(rb"^([a-z]{1,16})=([0-9A-Za-z]{0,20})(?:\[([0-9a-f]{2})\+([0-9a-f]{2})\])?")
MAX_CLIENTS = 16
SILENCE = 200  # seconds; the camera reports every 30 to 60

CONFIG_SCHEMA = vol.Schema(
    {DOMAIN: vol.Schema({vol.Required("address"): vol.All(str, lambda a: str(ipaddress.IPv4Address(a)))})},
    extra=vol.ALLOW_EXTRA,
)
_LOGGER = logging.getLogger(__name__)


def parse(data):
    """kind, uid, battery in percent and signal in dBm; None if it is no camera."""
    m = MESSAGE.match(data)
    if not m:
        return None
    found = {"kind": m[1].decode(), "uid": m[2].decode()}
    if m[3]:
        found["battery"] = min(int(m[3], 16), 100)
        rssi = int(m[4], 16)
        found["rssi"] = rssi - 256 if rssi > 127 else rssi
    return found


class Standby:
    def __init__(self, on_message):
        self.on_message = on_message
        self.clients = set()
        self.silent_until = 0

    async def handle(self, reader, writer):
        peer = writer.get_extra_info("peername")[0]
        # The chip knows this address from the camera; nobody outside has business here.
        if not ipaddress.ip_address(peer).is_private or len(self.clients) >= MAX_CLIENTS or \
                time.monotonic() < self.silent_until:
            writer.close()
            return
        known = False
        try:
            while True:
                data = await asyncio.wait_for(reader.read(512), SILENCE)
                if not data:
                    break
                found = parse(data)
                if found is None:
                    break
                if not known:
                    known = True
                    self.clients.add(writer)
                writer.write(b"ok")
                await writer.drain()
                self.on_message({**found, "ip": peer})
        except (asyncio.TimeoutError, OSError):
            pass
        finally:
            self.clients.discard(writer)
            writer.close()

    def wake(self):
        self.silent_until = time.monotonic() + WAKE_SILENCE
        self.close()

    def close(self):
        for writer in list(self.clients):
            writer.close()


async def run(*args):
    """Exit code and output of a command."""
    process = await asyncio.create_subprocess_exec(
        *args, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
    out, _ = await process.communicate()
    return process.returncode, out.decode(errors="replace").strip()


async def add_address(hass, address):
    """Give the network card a second address. Returns the card, None on failure."""
    main = await network.async_get_source_ip(hass)
    _, out = await run("ip", "-o", "-4", "addr", "show")
    cards = {}
    for line in out.splitlines():
        fields = line.split()
        cards[fields[3].split("/")[0]] = fields[1]
    if main == address or main not in cards:
        _LOGGER.error("%s cannot be a second address next to %s", address, main)
        return None
    if address in cards:
        return cards[address]
    if (await run("ping", "-c", "2", "-W", "1", address))[0] == 0:
        _LOGGER.error("%s belongs to another device", address)
        return None
    code, out = await run("ip", "addr", "add", f"{address}/32", "dev", cards[main])
    if code:
        _LOGGER.error("Cannot add %s: %s", address, out)
        return None
    return cards[main]


async def async_setup(hass, config):
    standby = Standby(lambda found: hass.bus.async_fire(f"{DOMAIN}_message", found))
    address = config[DOMAIN]["address"]
    card = await add_address(hass, address)
    if not card:
        return False
    try:
        server = await asyncio.start_server(standby.handle, address, PORT)
    except OSError as err:
        _LOGGER.error("%s port %s is not free: %s", address, PORT, err)
        return False
    _LOGGER.info("Listening on %s port %s", address, PORT)

    async def wake(_call):
        standby.wake()

    async def stop(_event):
        server.close()
        standby.close()
        await run("ip", "addr", "del", f"{address}/32", "dev", card)

    hass.services.async_register(DOMAIN, "wake", wake)
    hass.bus.async_listen_once(EVENT_HOMEASSISTANT_STOP, stop)
    return True
