"""PCM helpers: WAV packing, streaming resampling and file decoding.

Devices speak mono PCM16 at a rate they declare. Hermes's TTS produces files
(MP3/OGG/WAV, provider dependent) or streaming PCM at the provider's rate, so
everything is normalised here before it reaches a device. Pure Python (no
``audioop``, removed in 3.13); ffmpeg is used for compressed formats when
present.
"""

from __future__ import annotations

import io
import shutil
import subprocess
import sys
import wave
from array import array


class AudioDecodeError(RuntimeError):
    pass


def wav_bytes(pcm: bytes, rate: int, channels: int = 1) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)
    return buf.getvalue()


def _samples(pcm: bytes) -> array:
    a = array("h")
    a.frombytes(pcm[: len(pcm) - (len(pcm) % 2)])
    if sys.byteorder == "big":
        a.byteswap()
    return a


def _to_bytes(a: array) -> bytes:
    if sys.byteorder == "big":
        a = array("h", a)
        a.byteswap()
    return a.tobytes()


def downmix(samples: array, channels: int) -> array:
    if channels <= 1:
        return samples
    out = array("h")
    for i in range(0, len(samples) - channels + 1, channels):
        out.append(sum(samples[i : i + channels]) // channels)
    return out


class Resampler:
    """Streaming linear-interpolation resampler for mono/interleaved PCM16.

    Keeps the fractional read position and the last input sample between
    chunks, so a stream cut into arbitrary chunk sizes resamples exactly like
    one contiguous buffer.
    """

    def __init__(self, src_rate: int, dst_rate: int, channels: int = 1):
        if src_rate <= 0 or dst_rate <= 0:
            raise ValueError("sample rates must be positive")
        self.src_rate, self.dst_rate, self.channels = src_rate, dst_rate, max(1, channels)
        self._step = src_rate / dst_rate
        self._pos = 0.0
        self._prev: int | None = None
        self._odd = b""

    def process(self, pcm: bytes) -> bytes:
        data = self._odd + pcm
        frame_bytes = 2 * self.channels
        cut = len(data) - (len(data) % frame_bytes)
        self._odd = data[cut:]
        mono = downmix(_samples(data[:cut]), self.channels)
        if self.src_rate == self.dst_rate:
            return _to_bytes(mono)
        buf = mono if self._prev is None else array("h", [self._prev]) + mono
        n = len(buf)
        if n < 2:
            if n == 1:
                self._prev = buf[0]
            return b""
        out = array("h")
        pos, step = self._pos, self._step
        last = n - 1
        while pos < last:
            i = int(pos)
            a = buf[i]
            out.append(int(a + (buf[i + 1] - a) * (pos - i)))
            pos += step
        # The next chunk is prefixed with this chunk's last sample (index 0).
        self._pos = pos - last
        self._prev = buf[last]
        return _to_bytes(out)


def resample(pcm: bytes, src_rate: int, dst_rate: int, channels: int = 1) -> bytes:
    return Resampler(src_rate, dst_rate, channels).process(pcm)


def decode_file(path: str, rate: int) -> bytes:
    """Decode an audio file to mono PCM16 at ``rate``."""
    try:
        with wave.open(path, "rb") as w:
            if w.getsampwidth() == 2 and w.getcomptype() == "NONE":
                raw = w.readframes(w.getnframes())
                return resample(raw, w.getframerate(), rate, w.getnchannels())
    except (wave.Error, EOFError):
        pass  # not a plain PCM WAV; fall through to ffmpeg
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise AudioDecodeError(f"cannot decode {path}: not PCM WAV and ffmpeg is not installed")
    proc = subprocess.run(
        [ffmpeg, "-nostdin", "-v", "error", "-i", path, "-f", "s16le", "-acodec", "pcm_s16le", "-ac", "1",
         "-ar", str(rate), "-"],
        capture_output=True,
        timeout=120,
    )
    if proc.returncode != 0:
        raise AudioDecodeError(f"ffmpeg failed: {proc.stderr.decode(errors='replace').strip()[:200]}")
    return proc.stdout


def duration_s(pcm: bytes, rate: int) -> float:
    return len(pcm) / 2 / rate if rate else 0.0


# IMA ADPCM, one self-contained block per audio frame: a quarter of the bytes of
# pcm16, so speech keeps up on slow, high-latency links. Layout (little-endian):
# int16 first sample, uint8 step index, uint8 padding nibbles (0/1), then 4-bit
# codes for the remaining samples, low nibble first. The device's decoder is
# firmware/core/src/adpcm.cpp.
_ADPCM_STEPS = (
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
    73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408,
    449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
    9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767)
_ADPCM_INDEX = (-1, -1, -1, -1, 2, 4, 6, 8)
ADPCM_HEADER = 4


class AdpcmEncoder:
    """Encodes pcm16 frames as IMA ADPCM blocks, carrying the step index across blocks."""

    def __init__(self):
        self.index = 0

    def encode(self, pcm: bytes) -> bytes:
        samples = _samples(pcm)
        n = len(samples)
        if n == 0:
            return b""
        steps, adjust = _ADPCM_STEPS, _ADPCM_INDEX
        predictor = samples[0]
        index = self.index
        out = bytearray(ADPCM_HEADER + n // 2)
        out[0:2] = int(predictor).to_bytes(2, "little", signed=True)
        out[2] = index
        out[3] = (n - 1) % 2
        for i in range(1, n):
            step = steps[index]
            diff = samples[i] - predictor
            code = 0
            if diff < 0:
                code, diff = 8, -diff
            if diff >= step:
                code |= 4
                diff -= step
            half = step >> 1
            if diff >= half:
                code |= 2
                diff -= half
            if diff >= step >> 2:
                code |= 1
            delta = step >> 3
            if code & 4:
                delta += step
            if code & 2:
                delta += half
            if code & 1:
                delta += step >> 2
            predictor = predictor - delta if code & 8 else predictor + delta
            predictor = -32768 if predictor < -32768 else 32767 if predictor > 32767 else predictor
            index += adjust[code & 7]
            index = 0 if index < 0 else 88 if index > 88 else index
            pos = ADPCM_HEADER + (i - 1) // 2
            out[pos] |= code if (i - 1) % 2 == 0 else code << 4
        self.index = index
        return bytes(out)


def adpcm_decode(block: bytes) -> bytes:
    """pcm16 for one block (the reference the firmware's decoder matches)."""
    if len(block) < ADPCM_HEADER or block[2] > 88 or block[3] > 1 or block[3] > (len(block) - ADPCM_HEADER) * 2:
        raise ValueError("malformed ADPCM block")
    predictor = int.from_bytes(block[0:2], "little", signed=True)
    index = block[2]
    n = 1 + (len(block) - ADPCM_HEADER) * 2 - block[3]
    out = array("h", [predictor])
    for i in range(1, n):
        byte = block[ADPCM_HEADER + (i - 1) // 2]
        code = byte & 0x0F if (i - 1) % 2 == 0 else byte >> 4
        step = _ADPCM_STEPS[index]
        delta = step >> 3
        if code & 4:
            delta += step
        if code & 2:
            delta += step >> 1
        if code & 1:
            delta += step >> 2
        predictor = predictor - delta if code & 8 else predictor + delta
        predictor = max(-32768, min(32767, predictor))
        index = max(0, min(88, index + _ADPCM_INDEX[code & 7]))
        out.append(predictor)
    return _to_bytes(out)
