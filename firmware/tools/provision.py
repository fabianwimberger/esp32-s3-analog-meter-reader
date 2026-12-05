#!/usr/bin/env python3
"""Sets an esp32-s3-meter's WiFi over USB (Improv Serial), no browser needed.

Lists the networks the device sees, asks which one to join and prompts for
its password without echoing it. The device tests the credentials, saves
them only if they work, prints its web UI address and restarts.

    python tools/provision.py [--port /dev/ttyACM0]

Needs pyserial (part of the ESP-IDF Python environment).
"""

from __future__ import annotations

import argparse
import getpass
import sys
import time

import serial

HEADER = b"IMPROV"
TYPE_STATE, TYPE_ERROR, TYPE_RPC, TYPE_RESULT = 0x01, 0x02, 0x03, 0x04
CMD_WIFI, CMD_STATE, CMD_INFO, CMD_SCAN = 0x01, 0x02, 0x03, 0x04
STATE_PROVISIONED = 0x04
ERRORS = {0x01: "invalid request", 0x02: "unknown request", 0x03: "could not join the network", 0xFF: "unknown"}


def frame(packet_type: int, data: bytes) -> bytes:
    body = HEADER + bytes([1, packet_type, len(data)]) + data
    return body + bytes([sum(body) & 0xFF]) + b"\n"


def rpc(command: int, data: bytes = b"") -> bytes:
    return frame(TYPE_RPC, bytes([command, len(data)]) + data)


def strings(data: bytes) -> list[str]:
    """Decodes an RPC result's length-prefixed strings (after command + length)."""
    out, pos = [], 2
    while pos < len(data):
        n = data[pos]
        out.append(data[pos + 1 : pos + 1 + n].decode(errors="replace"))
        pos += 1 + n
    return out


class Device:
    def __init__(self, port: str):
        self.serial = serial.Serial()
        self.serial.port = port
        self.serial.baudrate = 115200
        self.serial.timeout = 0.2
        # Both lines low: on the USB-Serial/JTAG port they would reset the chip.
        self.serial.dtr = False
        self.serial.rts = False
        self.serial.open()
        self.buf = b""

    def packets(self, timeout: float):
        """Yields (type, data) for each valid packet until the timeout; log text is skipped."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            self.buf += self.serial.read(256)
            while True:
                start = self.buf.find(HEADER)
                if start < 0:
                    self.buf = self.buf[-(len(HEADER) - 1) :]
                    break
                self.buf = self.buf[start:]
                if len(self.buf) < 9 or len(self.buf) < 10 + self.buf[8]:
                    break
                length = self.buf[8]
                body, check = self.buf[: 9 + length], self.buf[9 + length]
                self.buf = self.buf[10 + length :]
                if body[6] == 1 and sum(body) & 0xFF == check:
                    yield body[7], body[9:]

    def send(self, packet: bytes) -> None:
        self.serial.write(packet)

    def request(self, command: int, timeout: float = 5.0) -> list[list[str]]:
        """Sends an RPC and collects its results; a scan ends with an empty one."""
        self.send(rpc(command))
        results = []
        for packet_type, data in self.packets(timeout):
            if packet_type == TYPE_ERROR and data[0] != 0:
                sys.exit(f"device error: {ERRORS.get(data[0], data[0])}")
            if packet_type == TYPE_RESULT and data[0] == command:
                values = strings(data)
                if command != CMD_SCAN or not values:
                    return results + [values] if values else results
                results.append(values)
        return results


def choose_ssid(networks: list[list[str]]) -> str:
    for i, (ssid, rssi, secure) in enumerate(networks, 1):
        print(f"  {i:2}. {ssid}  ({rssi} dBm{'' if secure == 'YES' else ', open'})")
    answer = input("Network (number or name): ").strip()
    if answer.isdigit() and 1 <= int(answer) <= len(networks):
        return networks[int(answer) - 1][0]
    return answer


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", default="/dev/ttyACM0")
    args = parser.parse_args()

    device = Device(args.port)
    info = device.request(CMD_INFO)
    if not info:
        sys.exit("no answer -- is the esp32-s3-meter firmware running on that port?")
    name, version, chip, device_name = info[0]
    print(f"{device_name}: {name} {version} on {chip}")

    print("Scanning...")
    ssid = choose_ssid(device.request(CMD_SCAN, timeout=10.0))
    password = getpass.getpass(f"Password for {ssid} (empty for an open network): ")
    ssid_bytes, password_bytes = ssid.encode(), password.encode()
    if not 0 < len(ssid_bytes) <= 32 or len(password_bytes) > 64:
        sys.exit("SSID must be 1-32 bytes and the password at most 64")

    print("Joining...")
    payload = bytes([len(ssid_bytes)]) + ssid_bytes + bytes([len(password_bytes)]) + password_bytes
    device.send(rpc(CMD_WIFI, payload))
    for packet_type, data in device.packets(timeout=30.0):
        if packet_type == TYPE_ERROR and data[0] != 0:
            sys.exit(f"failed: {ERRORS.get(data[0], data[0])}; the previous settings are kept")
        if packet_type == TYPE_RESULT and data[0] == CMD_WIFI:
            url = strings(data)
            print(f"Joined. The device restarts; web UI at {url[0] if url else 'its IP address'}")
            return
        if packet_type == TYPE_STATE and data[0] == STATE_PROVISIONED:
            continue
    sys.exit("no answer within 30 s")


if __name__ == "__main__":
    main()
