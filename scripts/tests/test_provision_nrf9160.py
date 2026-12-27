#
# Copyright (c) 2026 Jonas Remmert
#
# SPDX-License-Identifier: Apache-2.0
#

import base64
import sys
import zlib
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import provision_nrf9160 as prov

IMEI = "352656101080664"
CSR = bytes(range(200))
CHAIN = b"-----BEGIN CERTIFICATE-----\n" + b"A" * 1300 + b"\n-----END CERTIFICATE-----\n"
ROOT = b"-----BEGIN CERTIFICATE-----\nroot\n-----END CERTIFICATE-----\n"


class FakeDevice:
    """Zephyr shell with the at and waterlevel cred commands behind a serial port."""

    def __init__(self, creds: dict[tuple[int, int], bytes] | None = None) -> None:
        self.creds = creds or {}
        self.commands: list[str] = []
        self.offline = False
        self.corrupt = False
        self.store_failures = 0
        self.client_running = True
        self.modem_fw = "mfw_nrf9160_1.3.6"
        self.stop_reply = (
            "stop: ok\n[00:01:02.000,000] <inf> app_lwm2m: LwM2M client and network stopped"
        )
        self.upload = b""
        self.rx = b""
        self.tx = b""

    @property
    def in_waiting(self) -> int:
        return len(self.tx)

    def reset_input_buffer(self) -> None:
        self.tx = b""

    def flush(self) -> None:
        pass

    def read(self, size: int) -> bytes:
        data, self.tx = self.tx[:size], self.tx[size:]
        return data

    def write(self, data: bytes) -> None:
        self.rx += data
        while b"\r" in self.rx:
            line, self.rx = self.rx.split(b"\r", 1)
            assert len(line) < 256
            command = line.decode()
            self.commands.append(command)
            reply = self.handle(command).replace("\n", "\r\n")
            self.tx += f"{command}\r\n\x1b[0m{reply}\r\n\x1b[1;32muart:~$ \x1b[m".encode()

    def handle(self, command: str) -> str:
        if command.startswith("at "):
            return self.at(command[3:])
        if command == "waterlevel stop":
            self.client_running = "stopped" not in self.stop_reply
            return self.stop_reply
        verb, *args = command.removeprefix("waterlevel cred ").split()
        if verb == "clear":
            self.upload = b""
        elif verb == "append":
            self.upload += base64.b64decode(args[0], validate=True)
        elif verb == "store":
            if self.corrupt or int(args[1], 16) != zlib.crc32(self.upload):
                return "cred: error -77"
            if self.store_failures:
                self.store_failures -= 1
                return "cred: error -1"
            if not self.offline or self.client_running:
                return "cred: error -1"
            self.creds[prov.SEC_TAG, {"ca": prov.CA, "cert": prov.CERT}[args[0]]] = self.upload
        return f"cred: ok {len(self.upload)}"

    def at(self, command: str) -> str:
        if command == "AT+CGMR":
            return f"{self.modem_fw}\n\nOK"
        if command == "AT+CGSN":
            return f"{IMEI}\n\nOK"
        if command == "AT+CFUN=4":
            self.offline = True
            return "OK"
        if command.startswith("AT%CMNG=1,"):
            tag = int(command.split(",")[1])
            lines = [f'%CMNG: {t},{c},"{"AB" * 32}"' for t, c in self.creds if t == tag]
            return "\n".join([*lines, "OK"])
        if command.startswith("AT%CMNG=3,"):
            tag, cred_type = map(int, command.split(",")[1:])
            found = self.creds.pop((tag, cred_type), None)
            return "OK" if found is not None else "ERROR"
        if command.startswith("AT%KEYGEN="):
            assert command == f'AT%KEYGEN={prov.SEC_TAG},2,0,\\"CN=urn:imei:{IMEI}\\"'
            assert (prov.SEC_TAG, prov.KEY) not in self.creds
            self.creds[prov.SEC_TAG, prov.KEY] = b"key"
            csr = base64.urlsafe_b64encode(CSR).decode().rstrip("=")
            return f'%KEYGEN: "{csr}.0oRDoQEmoQRBIVhM"\n\nOK'
        return "ERROR"


def run(device: FakeDevice, **kwargs) -> str:
    def sign(endpoint: str, csr: bytes) -> bytes:
        assert (endpoint, csr) == (f"urn:imei:{IMEI}", CSR)
        return CHAIN

    return prov.provision(prov.Shell(device, settle=0), sign, ROOT, log=lambda _: None, **kwargs)


def test_provision_writes_one_tag():
    device = FakeDevice({(prov.SEC_TAG, prov.CA): b"x1", (prov.LEGACY_CA_TAG, prov.CA): b"x2"})
    assert run(device) == f"urn:imei:{IMEI}"
    assert device.creds == {
        (prov.SEC_TAG, prov.KEY): b"key",
        (prov.SEC_TAG, prov.CERT): CHAIN,
        (prov.SEC_TAG, prov.CA): ROOT,
    }


def test_existing_key_needs_force():
    device = FakeDevice({(prov.SEC_TAG, prov.KEY): b"old"})
    with pytest.raises(prov.ProvisionError, match="--force"):
        run(device)
    assert device.creds == {(prov.SEC_TAG, prov.KEY): b"old"}
    assert not device.offline
    assert device.client_running
    run(device, force=True)
    assert device.creds[prov.SEC_TAG, prov.KEY] == b"key"


@pytest.mark.parametrize("modem_fw", ["mfw_nrf9160_1.3.4", "mfw_nrf91x1_2.0.2"])
def test_unsupported_modem_firmware_keeps_credentials(modem_fw):
    device = FakeDevice({(prov.SEC_TAG, prov.CA): b"old"})
    device.modem_fw = modem_fw
    with pytest.raises(prov.ProvisionError, match="modem firmware"):
        run(device, force=True)
    assert device.creds == {(prov.SEC_TAG, prov.CA): b"old"}
    assert device.client_running


def test_failed_stop_keeps_credentials():
    device = FakeDevice({(prov.SEC_TAG, prov.CA): b"old"})
    device.stop_reply = "stop failed: -11"
    with pytest.raises(prov.ProvisionError, match="stop failed"):
        run(device)
    assert device.creds == {(prov.SEC_TAG, prov.CA): b"old"}


def test_parse_cred_types_accepts_spaces():
    response = '%CMNG: 42769,0,"AB"\n%CMNG: 42769, 2, "CD"\n%CMNG: 42770,1,"EF"\nOK\n'
    assert prov.parse_cred_types(response, 42769) == {0, 2}


def test_corrupt_upload_fails():
    device = FakeDevice()
    device.corrupt = True
    with pytest.raises(prov.ProvisionError, match="cred store failed: -77"):
        run(device)


def test_store_is_retried():
    device = FakeDevice()
    device.store_failures = 2
    run(device)
    assert device.creds[prov.SEC_TAG, prov.CERT] == CHAIN


def test_signer_checks_its_inputs_first(tmp_path):
    with pytest.raises(prov.ProvisionError, match="pki.py is missing"):
        prov.pki_signer(tmp_path, tmp_path, tmp_path)


def test_at_error_is_reported():
    with pytest.raises(prov.ProvisionError, match=r"AT\+NOPE failed: ERROR"):
        prov.Shell(FakeDevice()).at("AT+NOPE")


def test_oversized_credential_is_rejected():
    with pytest.raises(prov.ProvisionError, match="modem limit"):
        prov.Shell(FakeDevice()).store("ca", b"x" * 4097)


@pytest.mark.parametrize("response", ["OK", "35265610108066\n\nOK"])
def test_parse_imei_rejects(response):
    with pytest.raises(prov.ProvisionError):
        prov.parse_imei(response)


@pytest.mark.parametrize("length", [198, 199, 200])
def test_parse_keygen_restores_padding(length):
    text = base64.urlsafe_b64encode(CSR[:length]).decode().rstrip("=")
    assert prov.parse_keygen(f'%KEYGEN: "{text}.AAAA"\nOK\n') == CSR[:length]


def test_chunks_decode_independently():
    parts = list(prov.chunks(CHAIN))
    assert all(len(p) <= prov.CHUNK_LEN and len(p) % 4 == 0 for p in parts)
    assert b"".join(base64.b64decode(p) for p in parts) == CHAIN


def test_discover_port(tmp_path):
    with pytest.raises(prov.ProvisionError, match="no Thingy:91"):
        prov.discover_port(tmp_path)
    p1 = tmp_path / "usb-Nordic_Semiconductor_Thingy91_111-if01"
    p1.write_text("")
    assert prov.discover_port(tmp_path) == str(p1)
    (tmp_path / "usb-Nordic_Semiconductor_Thingy91_222-if01").write_text("")
    with pytest.raises(prov.ProvisionError, match="multiple Thingy:91"):
        prov.discover_port(tmp_path)
