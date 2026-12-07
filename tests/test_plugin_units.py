"""Hermes-independent plugin modules: text shaping, audio, device store."""

import io
import math
import struct
import wave

import pytest

from hermes_gadget_plugin import audio, textfmt
from hermes_gadget_plugin.store import DeviceStore


# -- text --------------------------------------------------------------------------------

def test_markdown_is_flattened_for_small_screens():
    md = "# Title\n\n**Bold** and *italic* and `code`.\n\n- one\n- two\n\n[link text](https://x.y)\n\n---"
    out = textfmt.for_device(md)
    assert "#" not in out and "**" not in out and "`" not in out and "](" not in out
    assert "Bold and italic and code." in out
    assert "* one" in out and "link text" in out


def test_typography_and_accents_fold_to_ascii_and_emoji_drop():
    out = textfmt.for_device("Café “quoted” — it’s 20°C \U0001F600")
    assert out == "Cafe \"quoted\" - it's 20 degC"


def test_spanish_display_keeps_accents_and_normalizes_combining_characters():
    text = "**¿Qué tal, niño?** ¡Pingüino! Cafe\u0301 — 20°C 😀"
    assert textfmt.for_device(text, "utf8-es") == "¿Qué tal, niño? ¡Pingüino! Café - 20 degC"
    assert textfmt.for_device(text) == "Que tal, nino? Pinguino! Cafe - 20 degC"
    assert textfmt.for_device("ÁÉÍÓÚÜÑ áéíóúüñ ¿¡", "utf8-es") == "ÁÉÍÓÚÜÑ áéíóúüñ ¿¡"


def test_think_blocks_never_reach_the_screen():
    assert textfmt.for_device("<think>secret plan</think>Answer") == "Answer"


def test_code_fences_keep_their_content():
    assert textfmt.for_device("```python\nprint(1)\n```") == "print(1)"


# -- audio -------------------------------------------------------------------------------

def _sine(rate: int, seconds: float, freq: float = 440.0) -> bytes:
    return b"".join(struct.pack("<h", int(10000 * math.sin(2 * math.pi * freq * i / rate)))
                    for i in range(int(rate * seconds)))


@pytest.mark.parametrize("src,dst", [(24000, 16000), (16000, 24000), (22050, 16000), (16000, 16000)])
def test_resampler_output_length_tracks_the_rate_ratio(src, dst):
    pcm = _sine(src, 1.0)
    out = audio.resample(pcm, src, dst)
    assert abs(len(out) // 2 - dst) <= 2


def test_chunked_resampling_equals_one_shot():
    pcm = _sine(24000, 0.5)
    whole = audio.resample(pcm, 24000, 16000)
    r = audio.Resampler(24000, 16000)
    pieces = b"".join(r.process(pcm[i:i + 777]) for i in range(0, len(pcm), 777))  # odd sizes split samples
    assert len(pieces) == len(whole)
    a = struct.unpack(f"<{len(whole) // 2}h", whole)
    b = struct.unpack(f"<{len(pieces) // 2}h", pieces)
    assert max(abs(x - y) for x, y in zip(a, b)) <= 1


def test_stereo_input_is_downmixed():
    mono = _sine(16000, 0.1)
    stereo = b"".join(mono[i:i + 2] * 2 for i in range(0, len(mono), 2))
    assert audio.Resampler(16000, 16000, channels=2).process(stereo) == mono


def test_wav_round_trip_through_decode(tmp_path):
    pcm = _sine(24000, 0.25)
    path = tmp_path / "a.wav"
    path.write_bytes(audio.wav_bytes(pcm, 24000))
    decoded = audio.decode_file(str(path), 16000)
    assert abs(len(decoded) // 2 - 4000) <= 2
    with wave.open(io.BytesIO(audio.wav_bytes(pcm, 24000))) as w:
        assert (w.getframerate(), w.getnchannels(), w.getsampwidth()) == (24000, 1, 2)


# -- store -------------------------------------------------------------------------------

def test_store_persists_enrollment_and_hides_keys(tmp_path):
    store = DeviceStore(tmp_path)
    store.enroll("hg-0123456789abcdef", b"k" * 32, name="Kitchen", board="b")
    again = DeviceStore(tmp_path)
    assert again.key_for("hg-0123456789abcdef") == b"k" * 32
    listed = again.devices()["hg-0123456789abcdef"]
    assert listed["name"] == "Kitchen" and "key" not in listed
    assert again.forget("hg-0123456789abcdef")
    assert DeviceStore(tmp_path).key_for("hg-0123456789abcdef") is None


def test_pairing_codes_expire(tmp_path):
    store = DeviceStore(tmp_path)
    store.remember_pairing("hg-0123456789abcdef", "ABCD2345", "hermes pairing approve gadget ABCD2345", ttl_s=60)
    assert store.pairing_for("hg-0123456789abcdef")[0] == "ABCD2345"
    store.remember_pairing("hg-0123456789abcdef", "ABCD2345", "cmd", ttl_s=-1)
    assert store.pairing_for("hg-0123456789abcdef") is None


def test_store_changes_from_another_process_are_seen(tmp_path):
    """The gateway keeps its DeviceStore open; `hermes gadget forget` edits the same file from another process."""
    gateway = DeviceStore(tmp_path)
    gateway.enroll("hg-0123456789abcdef", b"k" * 32, name="Kitchen", board="b")

    cli = DeviceStore(tmp_path)  # a second process: fresh instance on the same file
    assert cli.forget("hg-0123456789abcdef")

    gateway.touch("hg-0123456789abcdef", firmware="0.2.0")  # the device reconnects
    assert gateway.key_for("hg-0123456789abcdef") is None, "a forgotten key must not be resurrected by the gateway"
    assert DeviceStore(tmp_path).key_for("hg-0123456789abcdef") is None

    cli.enroll("hg-fedcba9876543210", b"j" * 32)  # and the other way round
    assert gateway.key_for("hg-fedcba9876543210") == b"j" * 32


def test_an_unapproved_device_expires_and_an_approved_one_stays(tmp_path, monkeypatch):
    from hermes_gadget_plugin import store as storemod

    now = {"t": 1_000_000.0}
    monkeypatch.setattr(storemod.time, "time", lambda: now["t"])
    store = DeviceStore(tmp_path)
    store.enroll("hg-0123456789abcdef", b"k" * 32, name="Stranger", address="10.0.0.9")
    store.enroll("hg-fedcba9876543210", b"j" * 32, name="Mine")
    store.confirm("hg-fedcba9876543210")
    assert set(store.pending()) == {"hg-0123456789abcdef"}
    assert store.devices()["hg-0123456789abcdef"]["pending"] is True
    assert store.devices()["hg-fedcba9876543210"]["pending"] is False

    now["t"] += storemod.PENDING_TTL_S - 1
    store.touch("hg-0123456789abcdef")  # still in contact: the clock restarts
    now["t"] += storemod.PENDING_TTL_S - 1
    assert store.key_for("hg-0123456789abcdef") == b"k" * 32

    now["t"] += 2  # no contact for a whole TTL
    assert store.key_for("hg-0123456789abcdef") is None, "an unapproved record is gone after its TTL"
    assert "hg-0123456789abcdef" not in store.devices()
    assert store.key_for("hg-fedcba9876543210") == b"j" * 32, "an approved record stays"


def test_forget_serializes_with_a_gateway_write(tmp_path, monkeypatch):
    import threading
    from concurrent.futures import ThreadPoolExecutor, TimeoutError as FutureTimeoutError

    gateway, cli = DeviceStore(tmp_path), DeviceStore(tmp_path)
    device = "hg-0123456789abcdef"
    gateway.enroll(device, b"k" * 32)
    saving, release, forgetting = threading.Event(), threading.Event(), threading.Event()
    save = gateway._save

    def paused_save():
        saving.set()
        assert release.wait(5)
        save()

    def forget():
        forgetting.set()
        return cli.forget(device)

    monkeypatch.setattr(gateway, "_save", paused_save)
    with ThreadPoolExecutor(2) as pool:
        touch = pool.submit(gateway.touch, device)
        assert saving.wait(5)
        removed = pool.submit(forget)
        assert forgetting.wait(5)
        try:
            with pytest.raises(FutureTimeoutError):
                removed.result(timeout=0.15)
        finally:
            release.set()
        touch.result(timeout=5)
        assert removed.result(timeout=5)
    assert gateway.key_for(device) is None


def test_expired_devices_remove_orphan_pairings_from_disk(tmp_path, monkeypatch):
    import json
    from hermes_gadget_plugin import store as storemod

    now = [1000.0]
    monkeypatch.setattr(storemod.time, "time", lambda: now[0])
    store = DeviceStore(tmp_path)
    store.enroll("expired", b"k" * 32)
    store.remember_pairing("expired", "CODE", "cmd", ttl_s=7200)
    now[0] += storemod.PENDING_TTL_S + 1
    assert store.devices() == {}
    assert json.loads(store.path.read_text())["pairing"] == {}


def test_battery_log_writes_a_row_per_interval_and_at_once_on_a_power_change(tmp_path):
    import csv

    from hermes_gadget_plugin.battery_log import BatteryLog

    now = [1_700_000_000.0]
    log = BatteryLog(tmp_path, clock=lambda: now[0], interval_s=30)
    reading = {"battery_mv": 3950, "battery_percent": 72, "charging": 0, "external_power": 0, "battery_present": 1}
    assert log.record("hg-1/../x", reading) == tmp_path / "hg-1_.._x.csv"  # the id cannot leave the directory
    now[0] += 10
    assert log.record("hg-1/../x", {**reading, "battery_mv": 3949}) is None  # not due yet
    now[0] += 5
    assert log.record("hg-1/../x", {**reading, "charging": 1, "external_power": 1}) is not None  # USB plugged in
    now[0] += 30
    assert log.record("hg-1/../x", {**reading, "battery_mv": 3990, "charging": 1, "external_power": 1}) is not None
    assert log.record("hg-1/../x", {"temperature": 21}) is None  # no battery reading: nothing to log
    rows = list(csv.DictReader((tmp_path / "hg-1_.._x.csv").open()))
    assert [r["battery_mv"] for r in rows] == ["3950", "3950", "3990"]
    assert [r["charging"] for r in rows] == ["0", "1", "1"]
    assert rows[0]["unix_s"] == "1700000000" and rows[0]["battery_percent"] == "72"


def test_battery_log_rolls_over_a_full_file(tmp_path):
    from hermes_gadget_plugin.battery_log import BatteryLog

    now = [0.0]
    log = BatteryLog(tmp_path, clock=lambda: now[0], interval_s=1, max_bytes=200)
    for i in range(20):
        now[0] += 1
        log.record("hg-1", {"battery_mv": 4000 - i})
    assert (tmp_path / "hg-1.1.csv").exists()
    assert (tmp_path / "hg-1.csv").stat().st_size < 400
    assert (tmp_path / "hg-1.csv").read_text().startswith("time,unix_s,battery_mv")


def test_adpcm_blocks_are_a_quarter_of_pcm16_and_decode_back_close():
    rate, n = 16000, 640  # one 40 ms frame
    pcm = struct.pack(f"<{n}h", *(int(9000 * math.sin(i * 0.11) + 3000 * math.sin(i * 0.53)) for i in range(n)))
    enc = audio.AdpcmEncoder()
    first = enc.encode(pcm)
    second = enc.encode(pcm)  # the step index carries over, so the second block starts adapted
    assert len(first) == len(second) == audio.ADPCM_HEADER + n // 2
    back = struct.unpack(f"<{n}h", audio.adpcm_decode(second))
    orig = struct.unpack(f"<{n}h", pcm)
    noise = sum((a - b) ** 2 for a, b in zip(orig, back))
    signal = sum(a * a for a in orig)
    assert 10 * math.log10(signal / noise) > 20
    odd = enc.encode(pcm[:14])  # 7 samples: the last nibble is padding
    assert len(audio.adpcm_decode(odd)) == 14
    with pytest.raises(ValueError):
        audio.adpcm_decode(b"\x00\x00\xc8\x00")


def test_speech_goes_out_compressed_only_to_devices_that_offer_it():
    import asyncio

    from hermes_gadget_plugin import hub as hubmod

    class Session:
        speaker_rate = 16000

        def __init__(self, formats):
            self.speaker_formats = formats
            self.sent, self.messages = [], []

        async def send_json(self, message):
            self.messages.append(message)

        async def send_binary(self, data):
            self.sent.append(data)

    async def play(formats):
        session = Session(formats)
        out = hubmod.AudioOut(session, stream=3, src_rate=16000)
        await out.start()
        out.write(b"\x10\x00" * 640 * 3)
        out.finish()
        await asyncio.wait_for(out.done.wait(), 5)
        return session

    plain = asyncio.run(play(("pcm16",)))
    packed = asyncio.run(play(("pcm16", "ima-adpcm")))
    assert plain.messages[0]["format"] == "pcm16" and packed.messages[0]["format"] == "ima-adpcm"
    assert [len(f) for f in plain.sent] == [4 + 1280] * 3
    assert [len(f) for f in packed.sent] == [4 + audio.ADPCM_HEADER + 320] * 3
