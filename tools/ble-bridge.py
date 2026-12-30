#!/usr/bin/env python3
"""
The PC as the board's Bluetooth module (BK3432): a BLE peripheral the JK app
connects to, its data to and from a serial line, the MCU's USART2. With
tools/qemu-board.py --ble the firmware in QEMU (this one or stock) talks to the
real app.

    tools/ble-bridge.py --tty /dev/pts/N
    tools/qemu-board.py --ble                  # starts it on QEMU's USART2

On the BLE side it looks like the module: service FFE0 (FFE1: write, notify;
FFE2), the module's Device Information, and the same advertisement: the name
the MCU set (AT+NAME), services FFE0 and FEE7, manufacturer data 0x0b65 with
88 a0 and a MAC (the app's device identity on iPhones, which hide
addresses): the adapter's own unless --mac.

On the UART side, as the module: with no phone connected "AT" gets "OK",
"AT+NAME<name>" renames it; anything else is dropped. With a phone connected
(it subscribed to FFE1) AT lines get no answer and stay here (stock firmware
sends one every 100 ms; no answer is how it knows a phone is there), the
rest is transparent both ways; notifications in pieces of the connection's
MTU.

Needs BlueZ (bluetoothd) and an adapter with the peripheral role; uses
dbus-fast (bleak's own dependency), nothing else.
"""

import argparse
import asyncio
import os
import sys
import time
import tty

from dbus_fast import BusType, Message, MessageType, Variant
from dbus_fast.aio import MessageBus
from dbus_fast.service import ServiceInterface, dbus_property, method, PropertyAccess

BLUEZ = "org.bluez"
ROOT = "/org/jkbridge"
UUID = "0000{:04x}-0000-1000-8000-00805f9b34fb".format

# The BK3432's Device Information (read from the board's module)
DEVICE_INFO = {
    0x2a29: b"BEKEN SAS",			# manufacturer
    0x2a24: b"BK-BLE-1.0",			# model
    0x2a25: b"1.0.0.0-LE",			# serial
    0x2a27: b"1.0.0",			# hardware
    0x2a26: b"6.1.2",			# firmware
    0x2a28: b"6.3.0",			# software
    0x2a23: bytes.fromhex("123456fffe9abcde"),	# system ID
    0x2a2a: bytes.fromhex("ffeeddccbbaa"),		# IEEE regulatory
    0x2a50: bytes.fromhex("025e0440000003"),	# PnP ID
}
MANUFACTURER_ID = 0x0b65


LOG = {"file": None, "verbose": False}


def log(*a, detail=False):
    """To stderr (details only with -v), everything to --log"""
    text = " ".join(str(x) for x in a)
    if LOG["file"]:
        LOG["file"].write(f"{time.strftime('%H:%M:%S')}.{int(time.time() * 1000) % 1000:03d} {text}\n")
        LOG["file"].flush()
    if not detail or LOG["verbose"]:
        print("ble-bridge:", text, file=sys.stderr, flush=True)


# ---------------------------------------------------------------------------
# GATT objects (BlueZ's GattService1 / GattCharacteristic1 interfaces)

class Service(ServiceInterface):
    def __init__(self, path, uuid):
        super().__init__("org.bluez.GattService1")
        self.path, self.uuid, self.chars = path, uuid, []

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> "s":
        return self.uuid

    @dbus_property(access=PropertyAccess.READ)
    def Primary(self) -> "b":
        return True



class Characteristic(ServiceInterface):
    def __init__(self, service, n, uuid, flags, value=b"", on_write=None, on_notify=None):
        super().__init__("org.bluez.GattCharacteristic1")
        self.service = service
        self.path = f"{service.path}/char{n}"
        self.uuid, self.flags, self.value = uuid, flags, value
        self.on_write, self.on_notify = on_write, on_notify
        self.notifying = False
        service.chars.append(self)

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> "s":
        return self.uuid

    @dbus_property(access=PropertyAccess.READ)
    def Service(self) -> "o":
        return self.service.path

    @dbus_property(access=PropertyAccess.READ)
    def Flags(self) -> "as":
        return self.flags

    @dbus_property(access=PropertyAccess.READ)
    def Notifying(self) -> "b":
        return self.notifying

    @dbus_property(access=PropertyAccess.READ)
    def Value(self) -> "ay":
        return self.value

    @method()
    def ReadValue(self, options: "a{sv}") -> "ay":
        off = options.get("offset", Variant("q", 0)).value
        log(f"read {self.uuid[4:8]} offset {off}", detail=True)
        return self.value[off:]

    @method()
    def WriteValue(self, value: "ay", options: "a{sv}"):
        if self.on_write:
            self.on_write(bytes(value), options)

    @method()
    def StartNotify(self):
        if not self.notifying:
            self.notifying = True
            if self.on_notify:
                self.on_notify(True)

    @method()
    def StopNotify(self):
        if self.notifying:
            self.notifying = False
            if self.on_notify:
                self.on_notify(False)

    def notify(self, data):
        self.value = data
        self.emit_properties_changed({"Value": data})



class Advertisement(ServiceInterface):
    def __init__(self, path, name, mac):
        super().__init__("org.bluez.LEAdvertisement1")
        # not self.name: ServiceInterface's own (the interface name)
        self.path, self.local_name, self.mac = path, name, mac

    @dbus_property(access=PropertyAccess.READ)
    def Type(self) -> "s":
        return "peripheral"

    @dbus_property(access=PropertyAccess.READ)
    def ServiceUUIDs(self) -> "as":
        return [UUID(0xffe0), UUID(0xfee7)]

    @dbus_property(access=PropertyAccess.READ)
    def ManufacturerData(self) -> "a{qv}":
        return {MANUFACTURER_ID: Variant("ay", b"\x88\xa0" + self.mac)}

    @dbus_property(access=PropertyAccess.READ)
    def LocalName(self) -> "s":
        return self.local_name

    # Flags 0x06 as the module (LE General Discoverable): without it BlueZ
    # sends no discoverable flag while the adapter isn't, and iOS lists only
    # discoverable peripherals
    @dbus_property(access=PropertyAccess.READ)
    def Discoverable(self) -> "b":
        return True

    @method()
    def Release(self):
        pass


# ---------------------------------------------------------------------------

class Bridge:
    def __init__(self, args):
        self.args = args
        self.name = args.name
        self.connected = False
        self.mtu = 23
        self.line = b""
        self.adv = None

    # -- UART side -------------------------------------------------------

    def uart_open(self):
        self.fd = os.open(self.args.tty, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        asyncio.get_running_loop().add_reader(self.fd, self.uart_readable)

    def uart_write(self, data):
        try:
            os.write(self.fd, data)
        except BlockingIOError:
            log("tty full: dropped", len(data))

    def uart_readable(self):
        try:
            data = os.read(self.fd, 4096)
        except (BlockingIOError, OSError):
            return
        if not data:
            return
        if self.connected:
            # The module keeps AT lines to itself with a phone connected:
            # no answer (stock takes that as "connected"), nothing passed on
            # (the app rejects stray bytes). Stock sends one every 100 ms
            if data.startswith(b"AT") and data.endswith(b"\r\n") and len(data) <= 64 \
                    and data[:-2].isascii() and b"\xaa\x55" not in data:
                log("kept from the phone:", data[:-2].decode(), detail=True)
                return
            self.to_phone(data)
            return
        # No phone: the module's own AT commands
        self.line += data
        while b"\n" in self.line:
            line, self.line = self.line.split(b"\n", 1)
            self.at(line.strip(b"\r\x00 "))
        self.line = self.line[-128:]

    def at(self, line):
        if not line.startswith(b"AT"):
            if line:
                log("no phone: dropped", line[:40])
            return
        if line.startswith(b"AT+NAME"):
            name = line[7:].decode(errors="replace")
            if name and name != self.name:
                self.name = name
                log(f"name {name!r}")
                asyncio.ensure_future(self.advertise())
        else:
            log(line.decode(errors="replace"), detail=True)
        self.uart_write(b"OK\r\n")

    # -- BLE side --------------------------------------------------------

    def to_phone(self, data):
        log("->phone", data.hex(), detail=True)
        n = max(20, self.mtu - 3)
        for i in range(0, len(data), n):
            self.ffe1.notify(data[i:i + n])

    def from_phone(self, data, options):
        if "mtu" in options and options["mtu"].value != self.mtu:
            self.mtu = options["mtu"].value
            log(f"MTU {self.mtu}")
        log("<-phone", data.hex(), detail=True)
        if not self.connected:
            log("data before a subscription: passed on")
        self.uart_write(data)

    def subscribed(self, on):
        self.connected = on
        self.line = b""
        log("phone connected" if on else "phone gone")

    async def advertise(self):
        mgr = self.adapter_obj.get_interface("org.bluez.LEAdvertisingManager1")
        if self.adv:
            try:
                await mgr.call_unregister_advertisement(self.adv.path)
            except Exception:
                pass
            self.bus.unexport(self.adv.path)
        # At "/": BlueZ reads an advertisement by GetManagedObjects on its
        # path, and dbus-fast answers that itself with the objects below the
        # path only, but at "/" with all (elsewhere: empty advertising data)
        self.adv = Advertisement("/", self.name, self.mac)
        self.bus.export(self.adv.path, self.adv)
        await mgr.call_register_advertisement(self.adv.path, {})
        log(f"advertising {self.name!r}, manufacturer data 88a0{self.mac.hex()}")

    async def watch_devices(self):
        """Logs BlueZ's device events: connections, pairing"""
        await self.bus.call(Message(destination="org.freedesktop.DBus", path="/org/freedesktop/DBus",
                                    interface="org.freedesktop.DBus", member="AddMatch", signature="s",
                                    body=["type='signal',sender='org.bluez',"
                                          "interface='org.freedesktop.DBus.Properties',"
                                          "member='PropertiesChanged',arg0='org.bluez.Device1'"]))
        prefix = f"/org/bluez/{self.args.adapter}/dev_"

        def handler(msg):
            if msg.message_type != MessageType.SIGNAL or not (msg.path or "").startswith(prefix):
                return
            changed = msg.body[1]
            keep = {k: v.value for k, v in changed.items()
                    if k in ("Connected", "Paired", "Bonded", "ServicesResolved", "Trusted")}
            if keep:
                dev = msg.path[len(prefix):].replace("_", ":")
                log(f"device {dev}: " + ", ".join(f"{k} {v}" for k, v in keep.items()))
        self.bus.add_message_handler(handler)

    async def run(self):
        self.bus = await MessageBus(bus_type=BusType.SYSTEM).connect()
        path = f"/org/bluez/{self.args.adapter}"
        intro = await self.bus.introspect(BLUEZ, path)
        self.adapter_obj = self.bus.get_proxy_object(BLUEZ, path, intro)
        adapter = self.adapter_obj.get_interface("org.bluez.Adapter1")
        if not await adapter.get_powered():
            await adapter.set_powered(True)
        addr = await adapter.get_address()
        mac = self.args.mac or addr
        self.mac = bytes.fromhex(mac.replace(":", ""))
        if len(self.mac) != 6:
            sys.exit("--mac: 6 bytes")

        uart = Service(f"{ROOT}/service0", UUID(0xffe0))
        self.ffe1 = Characteristic(uart, 0, UUID(0xffe1), ["write-without-response", "write", "notify"],
                                   on_write=self.from_phone, on_notify=self.subscribed)
        Characteristic(uart, 1, UUID(0xffe2), ["write-without-response"],
                       on_write=lambda d, o: log("FFE2 write", d.hex()))
        info = Service(f"{ROOT}/service1", UUID(0x180a))
        for n, (u, v) in enumerate(DEVICE_INFO.items()):
            Characteristic(info, n, UUID(u), ["read"], value=v)
        services = [uart, info]
        # BlueZ asks ROOT for GetManagedObjects: dbus-fast answers it with
        # the objects exported below
        for s in services:
            self.bus.export(s.path, s)
            for c in s.chars:
                self.bus.export(c.path, c)
        await self.watch_devices()
        gatt = self.adapter_obj.get_interface("org.bluez.GattManager1")
        await gatt.call_register_application(ROOT, {})
        log(f"GATT up on {self.args.adapter} ({addr})")
        await self.advertise()
        self.uart_open()
        log(f"UART {self.args.tty}")
        await self.watch_loop()

    async def watch_loop(self):
        """Logs when this event loop was held up (the tty unread meanwhile)"""
        step = 0.02
        loop = asyncio.get_running_loop()
        while True:
            t = loop.time()
            await asyncio.sleep(step)
            late = loop.time() - t - step
            if late > 0.1:
                log(f"event loop blocked {late * 1000:.0f} ms")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tty", required=True, help="the MCU's side: QEMU's USART2 pty, or a serial adapter")
    ap.add_argument("--name", default="JK-QEMU", help="advertised until the MCU sends AT+NAME")
    ap.add_argument("--mac", help="the MAC in the manufacturer data (default: the adapter's)")
    ap.add_argument("--adapter", default="hci0")
    ap.add_argument("-v", "--verbose", action="store_true", help="log the data and AT lines")
    ap.add_argument("--log", help="everything (data, AT lines, reads, device events) to this file")
    args = ap.parse_args()
    LOG["verbose"] = args.verbose
    if args.log:
        LOG["file"] = open(args.log, "a")
        log(f"--- start, tty {args.tty}", detail=True)
    try:
        asyncio.run(Bridge(args).run())
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
