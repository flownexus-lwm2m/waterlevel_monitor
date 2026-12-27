#!/usr/bin/env python3
# /// script
# requires-python = ">=3.14"
# dependencies = ["pyserial>=3.5"]
# ///
#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

"""Provision the X.509 device credentials of a Thingy:91 over its USB shell.

The nRF9160 modem generates the private key, which never leaves the modem.
This script signs the CSR with the deployment Intermediate CA (flownexus
devtools/pki.py) and writes the device certificate chain and the Root CA to
the same security tag. Needs the firmware build with shell.

Run with ``uv run scripts/provision_nrf9160.py --help``.
"""

from __future__ import annotations

import argparse
import base64
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from collections.abc import Callable, Iterator
from pathlib import Path

SEC_TAG = 42769  # CONFIG_WATERLEVEL_SEC_TAG
LEGACY_CA_TAG = 42770  # ISRG Root X2 of firmware up to v1.2.0
CA, CERT, KEY = 0, 1, 2  # AT%CMNG credential types
CHUNK_LEN = 160  # multiple of 4, below CONFIG_SHELL_CMD_BUFF_SIZE
MAX_CRED_LEN = 4096
MIN_MODEM_FW = (1, 3, 5)  # first version with X.509 over DTLS and Connection ID
ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
AT_DONE_RE = re.compile(
    r"^(OK|ERROR|\+CM[ES] ERROR: .*|Sending AT command failed .*)$", re.MULTILINE
)
# "stop: ok" only confirms the request; the log line follows when the client is down
STOP_DONE_RE = re.compile(r"^stop failed: -?\d+$|LwM2M client and network (stopped)$", re.MULTILINE)
BOOT_RE = re.compile(r"\*\*\* Booting ")
STORE_ATTEMPTS = 3
CRED_DONE_RE = re.compile(r"^cred: (ok|error) (-?\d+)$", re.MULTILINE)


DEFAULT_PORT_GLOB = "usb-Nordic_Semiconductor_Thingy*-if01"
SERIAL_BY_ID = Path("/dev/serial/by-id")


def discover_port(by_id: Path = SERIAL_BY_ID) -> str:
    matches = sorted(by_id.glob(DEFAULT_PORT_GLOB)) if by_id.is_dir() else []
    if len(matches) == 1:
        return str(matches[0])
    if not matches:
        raise ProvisionError(f"no Thingy:91 shell port found under {by_id}; pass --port")
    ports = ", ".join(str(p) for p in matches)
    raise ProvisionError(f"multiple Thingy:91 shell ports found ({ports}); pass --port")


class ProvisionError(Exception):
    pass


def clean(raw: str) -> str:
    """Remove terminal escape sequences and normalise line ends."""
    return ANSI_RE.sub("", raw).replace("\r\n", "\n").replace("\r", "\n")


def parse_imei(response: str) -> str:
    match = re.search(r"^(\d{15})$", response, re.MULTILINE)
    if not match:
        raise ProvisionError(f"no IMEI in response: {response!r}")
    return match.group(1)


def check_modem_firmware(response: str) -> None:
    match = re.search(r"^mfw_nrf9160_(\d+)\.(\d+)\.(\d+)", response, re.MULTILINE)
    if not match:
        raise ProvisionError(f"no nRF9160 modem firmware in response: {response!r}")
    if tuple(map(int, match.groups())) < MIN_MODEM_FW:
        minimum = ".".join(map(str, MIN_MODEM_FW))
        raise ProvisionError(f"modem firmware {match.group()} is older than {minimum}")


def parse_cred_types(response: str, tag: int) -> set[int]:
    """Return the credential types that AT%CMNG=1 lists for the tag."""
    return {int(t) for t in re.findall(rf"^%CMNG: {tag},\s*(\d+)", response, re.MULTILINE)}


def parse_keygen(response: str) -> bytes:
    """Return the CSR (DER) of a %KEYGEN response: "<base64url CSR>.<base64url COSE>"."""
    match = re.search(r'^%KEYGEN: "([A-Za-z0-9_-]+)={0,2}\.', response, re.MULTILINE)
    if not match:
        raise ProvisionError(f"no CSR in response: {response!r}")
    text = match.group(1)
    return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))


def keygen_command(tag: int, endpoint: str) -> str:
    # The Zephyr shell removes unescaped quotes
    return f'AT%KEYGEN={tag},{KEY},0,\\"CN={endpoint}\\"'


def chunks(data: bytes, size: int = CHUNK_LEN) -> Iterator[str]:
    text = base64.b64encode(data).decode()
    for i in range(0, len(text), size):
        yield text[i : i + size]


class Shell:
    """Zephyr shell on a serial port (pyserial interface: read, write, in_waiting)."""

    def __init__(self, port, settle: float = 1.0) -> None:
        self.port = port
        self.settle = settle

    def stop_client(self) -> None:
        """Stop the LwM2M client, whose retries would switch LTE on again."""
        response = self.run("waterlevel stop", STOP_DONE_RE, timeout=60)
        if not STOP_DONE_RE.search(response).group(1):
            raise ProvisionError("waterlevel stop failed")

    def run(self, command: str, done: re.Pattern[str], timeout: float = 10.0) -> str:
        self.port.reset_input_buffer()
        line = (command + "\r").encode()
        for i in range(0, len(line), 32):  # the shell RX ring buffer holds 64 bytes
            self.port.write(line[i : i + 32])
            self.port.flush()
            time.sleep(0.005)
        raw = b""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            raw += self.port.read(self.port.in_waiting or 1)
            text = clean(raw.decode(errors="replace"))
            # Match only complete lines
            if done.search(text[: text.rfind("\n") + 1]):
                return text
        raise ProvisionError(
            f"timeout after {command.split('=')[0]!r} "
            "(check that the shell build is flashed and the -if01 port is selected)"
        )

    def at(self, command: str, timeout: float = 10.0, check: bool = True) -> str:
        response = self.run(f"at {command}", AT_DONE_RE, timeout)
        result = AT_DONE_RE.search(response).group(1)
        if check and result != "OK":
            raise ProvisionError(f"{command.split('=')[0]} failed: {result}")
        return response

    def cred(self, arguments: str) -> int:
        response = self.run(f"waterlevel cred {arguments}", CRED_DONE_RE)
        status, value = CRED_DONE_RE.search(response).groups()
        if status != "ok":
            raise ProvisionError(f"cred {arguments.split()[0]} failed: {value}")
        return int(value)

    def store(self, name: str, pem: bytes) -> None:
        if len(pem) > MAX_CRED_LEN:
            raise ProvisionError(f"{name}: {len(pem)} bytes, the modem limit is {MAX_CRED_LEN}")
        for attempt in range(STORE_ATTEMPTS):
            try:
                self.cred("clear")
                for chunk in chunks(pem):
                    self.cred(f"append {chunk}")
                self.cred(f"store {name} {zlib.crc32(pem):08x}")
                return
            except ProvisionError:
                if attempt == STORE_ATTEMPTS - 1:
                    raise
                time.sleep(self.settle)


def provision(
    shell: Shell,
    sign: Callable[[str, bytes], bytes],
    root_ca: bytes,
    force: bool = False,
    log: Callable[[str], None] = print,
) -> str:
    """Provision the device and return its endpoint name.

    ``sign(endpoint, csr_der)`` returns the PEM chain (device, Intermediate CA).
    """
    tag = SEC_TAG
    check_modem_firmware(shell.at("AT+CGMR"))
    endpoint = f"urn:imei:{parse_imei(shell.at('AT+CGSN'))}"
    log(f"Endpoint {endpoint}")

    present = parse_cred_types(shell.at(f"AT%CMNG=1,{tag}"), tag)
    if KEY in present and not force:
        raise ProvisionError(f"sec_tag {tag} already holds a device key; use --force to replace it")

    shell.stop_client()
    shell.at("AT+CFUN=4", timeout=30)
    for cred_type in sorted(present):
        shell.at(f"AT%CMNG=3,{tag},{cred_type}")
    shell.at(f"AT%CMNG=3,{LEGACY_CA_TAG},{CA}", check=False)

    csr = parse_keygen(shell.at(keygen_command(tag, endpoint), timeout=60))
    log("Device key generated in the modem")
    try:
        shell.store("cert", sign(endpoint, csr))
        shell.store("ca", root_ca)
    except Exception as exc:
        raise ProvisionError(
            f"{exc} (modem key is already stored in sec_tag {tag}; re-run with --force)"
        ) from exc

    present = parse_cred_types(shell.at(f"AT%CMNG=1,{tag}"), tag)
    if not {CA, CERT, KEY} <= present:
        raise ProvisionError(f"sec_tag {tag} is incomplete: credential types {sorted(present)}")
    log(f"Root CA and device certificate chain stored in sec_tag {tag}")
    return endpoint


def pki_signer(flownexus_dir: Path, ca_dir: Path, out_dir: Path) -> Callable[[str, bytes], bytes]:
    pki = flownexus_dir / "devtools/pki.py"
    for path in (pki, ca_dir / "ca-intermediate.pem", ca_dir / "ca-intermediate.key"):
        if not path.is_file():
            raise ProvisionError(f"{path} is missing")
    if shutil.which("uv") is None:
        raise ProvisionError("uv is not installed")

    def sign(endpoint: str, csr: bytes) -> bytes:
        name = endpoint.replace(":", "_")
        cert, chain = out_dir / f"{name}.pem", out_dir / f"{name}-chain.pem"
        with tempfile.TemporaryDirectory() as tmp:
            csr_path = Path(tmp) / "device.csr"
            csr_path.write_bytes(csr)
            subprocess.run(
                ["uv", "run", str(pki), "sign-csr", "--force"]
                + ["--dir", str(ca_dir), "--csr", str(csr_path), "--endpoint", endpoint]
                + ["--out", str(cert), "--chain-out", str(chain)],
                check=True,
            )
        return chain.read_bytes()

    return sign


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--port",
        help="serial port of the shell (default: auto-detect single Thingy:91 -if01 port)",
    )
    parser.add_argument("--ca-dir", type=Path, required=True, help="CA directory of pki.py")
    parser.add_argument(
        "--flownexus-dir",
        type=Path,
        default=Path(__file__).resolve().parents[2] / "flownexus",
        help="flownexus checkout (default: next to this repository)",
    )
    parser.add_argument(
        "--out-dir", type=Path, help="device certificates (default: <ca-dir>/../devices)"
    )
    parser.add_argument("--force", action="store_true", help="replace an existing device key")
    args = parser.parse_args(argv)

    import serial

    ca_dir = args.ca_dir.expanduser().resolve()
    out_dir = (args.out_dir or ca_dir.parent / "devices").expanduser().resolve()
    try:
        port_path = args.port or discover_port()
        root_ca = (ca_dir / "ca-root.pem").read_bytes()
        out_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
        sign = pki_signer(args.flownexus_dir.expanduser().resolve(), ca_dir, out_dir)
        with serial.Serial(port_path, 115200, timeout=0.1, write_timeout=5) as port:
            shell = Shell(port)
            port.write(b"\x03")  # discard a partly typed line
            time.sleep(0.2)
            provision(shell, sign, root_ca, args.force)
            shell.at("AT+CFUN=0", timeout=30)
            try:
                shell.run("kernel reboot cold", BOOT_RE, timeout=30)
            except ProvisionError, OSError:
                print("Credentials stored, but no boot message: reopen the port and check")
                return 0
    except (ProvisionError, OSError, subprocess.CalledProcessError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print("Device restarts with the new credentials")
    return 0


if __name__ == "__main__":
    sys.exit(main())
