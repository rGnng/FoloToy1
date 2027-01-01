#!/usr/bin/env python3
"""
Generate offline neural TTS voice pack (storage_img/voice.pak) for FoloPlay.

Format (VPK1):
  Header (16 bytes, little-endian):
    magic[4]      = b"VPK1"
    sample_rate   = uint16 (16000)
    entry_count   = uint16 (N)
    data_offset   = uint32 (16 + N * 28)
    reserved      = uint32 (0)
  Index (N * 28 bytes, sorted ascending by lowercase key):
    key[20]       = NUL-padded ASCII key
    offset        = uint32 (byte offset in file)
    length        = uint32 (byte length of ADPCM payload)
  Payload (per clip):
    int16 init_predictor
    uint8 init_step_index
    uint8 reserved (0)
    uint8 nibbles[...]  (IMA-ADPCM 4-bit mono, low nibble first, high nibble second)

Usage:
  uv run --with edge-tts python3 tools/gen_voice_pak.py [--voice en-US-AriaNeural] [--rate +8%]
"""

import argparse
import asyncio
import math
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import edge_tts

SAMPLE_RATE = 16000

# Standard IMA-ADPCM tables (identical to C decoder in main/svc_tts.c)
IMA_INDEX_TABLE = [
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
]

IMA_STEP_TABLE = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
]

# Complete token dictionary (key -> spoken prompt for neural TTS)
CLIPS = {
    # Letters A-Z (clean standalone uppercase letter names)
    "a": "A.",
    "b": "B.",
    "c": "C.",
    "d": "D.",
    "e": "E.",
    "f": "F.",
    "g": "G.",
    "h": "H.",
    "i": "I.",
    "j": "J.",
    "k": "K.",
    "l": "L.",
    "m": "M.",
    "n": "N.",
    "o": "O.",
    "p": "P.",
    "q": "Q.",
    "r": "R.",
    "s": "S.",
    "t": "T.",
    "u": "U.",
    "v": "V.",
    "w": "W.",
    "x": "X.",
    "y": "Y.",
    "z": "Z.",

    # Digits & numbers (covers 0..999 naturally)
    "0": "Zero.",
    "1": "One.",
    "2": "Two.",
    "3": "Three.",
    "4": "Four.",
    "5": "Five.",
    "6": "Six.",
    "7": "Seven.",
    "8": "Eight.",
    "9": "Nine.",
    "10": "Ten.",
    "11": "Eleven.",
    "12": "Twelve.",
    "13": "Thirteen.",
    "14": "Fourteen.",
    "15": "Fifteen.",
    "16": "Sixteen.",
    "17": "Seventeen.",
    "18": "Eighteen.",
    "19": "Nineteen.",
    "20": "Twenty.",
    "30": "Thirty.",
    "40": "Forty.",
    "50": "Fifty.",
    "60": "Sixty.",
    "70": "Seventy.",
    "80": "Eighty.",
    "90": "Ninety.",
    "100": "One hundred.",
    "hundred": "Hundred.",

    # Units & Morse symbols
    "percent": "Percent.",
    "hz": "Hertz.",
    "db": "Decibels.",
    "plus": "Plus.",
    "minus": "Minus.",
    "slash": "Slash.",
    "dot": "Dot.",
    "comma": "Comma.",
    "question": "Question mark.",
    "equals": "Equals.",
    "at": "At.",

    # Host OS menu & status
    "main menu": "Main menu.",
    "battery": "Battery.",
    "m5code": "M 5 Code.",
    "gallery": "Gallery.",
    "wireless": "Wireless.",
    "png": "P N G.",
    "gif": "Gif.",
    "jpeg": "J peg.",
    "mjpeg": "M J peg.",
    "bluetooth": "Bluetooth.",
    "wi-fi": "Wi-Fi.",
    "brightness": "Brightness.",
    "volume": "Volume.",
    "voice": "Voice.",
    "sleep": "Sleep.",
    "sleep timer": "Sleep timer.",
    "minutes": "Minutes.",
    "power": "Power.",
    "scan": "Scan.",
    "scanning": "Scanning.",
    "disconnect": "Disconnect.",
    "disconnected": "Disconnected.",
    "unpair": "Unpair.",
    "unpaired": "Unpaired.",
    "back": "Back.",
    "reconnect": "Reconnect.",
    "connecting": "Connecting.",
    "device": "Device.",
    "on": "On.",
    "off": "Off.",
    "mute": "Mute.",
    "selected": "Selected.",
    "done": "Done.",
    "next": "Next.",
    "previous": "Previous.",
    "open": "Open.",
    "menu": "Menu.",
    "play": "Play.",
    "pause": "Pause.",

    # Ordinals 1st..20th (alphabetic keys for clean tokenization)
    "first": "First.",
    "second": "Second.",
    "third": "Third.",
    "fourth": "Fourth.",
    "fifth": "Fifth.",
    "sixth": "Sixth.",
    "seventh": "Seventh.",
    "eighth": "Eighth.",
    "ninth": "Ninth.",
    "tenth": "Tenth.",
    "eleventh": "Eleventh.",
    "twelfth": "Twelfth.",
    "thirteenth": "Thirteenth.",
    "fourteenth": "Fourteenth.",
    "fifteenth": "Fifteenth.",
    "sixteenth": "Sixteenth.",
    "seventeenth": "Seventeenth.",
    "eighteenth": "Eighteenth.",
    "nineteenth": "Nineteenth.",
    "twentieth": "Twentieth.",

    # m5code menu & options
    "training": "Training.",
    "tone": "Tone.",
    "wpm": "W P M.",
    "eff wpm": "Effective W P M.",
    "extra wsp": "Extra word space.",
    "lesson": "Lesson.",
    "groups": "Groups.",
    "ltr length": "Letter length.",
    "word display": "Word display.",
    "readout": "Readout.",
    "manual": "Manual.",
    "auto": "Auto.",
    "exit": "Exit.",
    "ltr grps": "Letter groups.",
    "words": "Words.",
    "callsigns": "Callsigns.",
    "word": "Word.",
    "start": "Start.",

    # TIMER app
    "timer": "Timer.",
    "countdown": "Countdown.",
    "stopwatch": "Stopwatch.",
    "pomodoro": "Pomodoro.",
    "interval": "Interval.",
    "ringtone": "Ringtone.",
    "work": "Work.",
    "break": "Break.",
    "rest": "Rest.",
    "rounds": "Rounds.",
    "lap": "Lap.",
    "resume": "resume!",
    "reset": "Reset.",
    "minute": "Minute.",
    "second": "Second.",
    "seconds": "Seconds.",
    "halfway": "Halfway.",
    "left": "Left.",
    "chime": "Chime.",
    "beep": "Beep.",
    "bell": "Bell.",
    "pulse": "Pulse.",
    "silent": "Silent.",
}


def encode_ima_adpcm(samples: list[int]) -> bytes:
    if not samples:
        return struct.pack("<hBB", 0, 0, 0)

    predictor = max(-32768, min(32767, samples[0]))
    step_idx = 0
    out = bytearray(struct.pack("<hBB", predictor, step_idx, 0))

    nibble_buf = 0
    have_low = False

    for s in samples[1:]:
        step = IMA_STEP_TABLE[step_idx]
        diff = s - predictor
        code = 0
        if diff < 0:
            code = 8
            diff = -diff

        delta = step >> 3
        if diff >= step:
            code |= 4
            diff -= step
            delta += step
        step >>= 1
        if diff >= step:
            code |= 2
            diff -= step
            delta += step
        step >>= 1
        if diff >= step:
            code |= 1
            delta += step

        if code & 8:
            predictor -= delta
        else:
            predictor += delta
        if predictor > 32767:
            predictor = 32767
        elif predictor < -32768:
            predictor = -32768

        step_idx += IMA_INDEX_TABLE[code]
        if step_idx < 0:
            step_idx = 0
        elif step_idx > 88:
            step_idx = 88

        if not have_low:
            nibble_buf = code & 0x0F
            have_low = True
        else:
            out.append(nibble_buf | ((code & 0x0F) << 4))
            have_low = False

    if have_low:
        out.append(nibble_buf)

    return bytes(out)


def mp3_to_clean_pcm(mp3_path: str) -> list[int]:
    cmd = [
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", mp3_path,
        "-af", "highpass=f=100",
        "-ac", "1", "-ar", str(SAMPLE_RATE),
        "-f", "s16le", "pipe:1",
    ]
    raw = subprocess.check_output(cmd)
    count = len(raw) // 2
    samples = list(struct.unpack(f"<{count}h", raw))
    if not samples:
        return []

    # Trim digital silence gently (0.25% peak) so soft fricatives (/s/, /f/, /x/, /z/, /t/) are NEVER clipped!
    win = SAMPLE_RATE // 200  # 80 samples = 5 ms
    peak = max(abs(x) for x in samples) or 1
    thresh = max(25, int(peak * 0.0025))

    start = 0
    for i in range(0, len(samples), win):
        blk = samples[i:i + win]
        rms = math.sqrt(sum(x * x for x in blk) / len(blk))
        if rms >= thresh:
            start = max(0, i - win * 2)  # Keep 10ms lead-in for soft consonant onsets
            break

    end = len(samples)
    for i in range(len(samples) - win, start, -win):
        blk = samples[i:i + win]
        rms = math.sqrt(sum(x * x for x in blk) / len(blk))
        if rms >= thresh:
            end = min(len(samples), i + win * 5)  # Keep 25ms tail so /s/ & plosive release ring out cleanly
            break

    samples = samples[start:end]
    if not samples:
        return []

    # Peak-normalize to 23500 (~ -2.9 dBFS) so volume matches Morse CW comfortably
    peak = max(abs(x) for x in samples) or 1
    gain = 23500.0 / float(peak)
    samples = [max(-32767, min(32767, int(round(x * gain)))) for x in samples]

    # Ultra-short 2 ms fade-in & 5 ms fade-out (click-free without muting consonant edges)
    fin = min(32, len(samples) // 6)
    fout = min(80, len(samples) // 6)
    for i in range(fin):
        samples[i] = int(samples[i] * i / fin)
    for i in range(fout):
        pos = len(samples) - 1 - i
        samples[pos] = int(samples[pos] * i / fout)

    return samples


async def synth_one(sem: asyncio.Semaphore, key: str, text: str, voice: str, rate: str, tmpdir: str) -> tuple[str, bytes, float]:
    async with sem:
        mp3_path = os.path.join(tmpdir, f"{abs(hash(key))}_{len(key)}.mp3")
        for attempt in range(3):
            try:
                comm = edge_tts.Communicate(text, voice, rate=rate)
                await comm.save(mp3_path)
                break
            except Exception as e:
                if attempt == 2:
                    raise RuntimeError(f"Failed TTS for '{key}' ({text}): {e}") from e
                await asyncio.sleep(0.5 * (attempt + 1))

        samples = await asyncio.to_thread(mp3_to_clean_pcm, mp3_path)
        adpcm = encode_ima_adpcm(samples)
        dur_s = len(samples) / float(SAMPLE_RATE)
        return key, adpcm, dur_s


async def build_pack(out_path: Path, voice: str, rate: str) -> None:
    sem = asyncio.Semaphore(8)
    with tempfile.TemporaryDirectory() as tmpdir:
        tasks = [
            synth_one(sem, k, v, voice, rate, tmpdir)
            for k, v in sorted(CLIPS.items())
        ]
        results = await asyncio.gather(*tasks)

    results.sort(key=lambda r: r[0].encode("ascii"))
    n = len(results)
    data_offset = 16 + n * 28

    header = struct.pack("<4sHHII", b"VPK1", SAMPLE_RATE, n, data_offset, 0)
    index = bytearray()
    payload = bytearray()
    cur_off = data_offset
    total_dur = 0.0

    for key, adpcm, dur_s in results:
        kbytes = key.encode("ascii")
        if len(kbytes) >= 20:
            raise ValueError(f"Key too long (>=20): {key}")
        index += kbytes + b"\x00" * (20 - len(kbytes))
        index += struct.pack("<II", cur_off, len(adpcm))
        payload += adpcm
        cur_off += len(adpcm)
        total_dur += dur_s

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(header + index + payload)
    print(f"Built {out_path}: {n} clips, {total_dur:.1f}s audio, {out_path.stat().st_size / 1024:.1f} KB ({voice}, rate={rate})")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--voice", default="en-US-AriaNeural")
    ap.add_argument("--rate", default="+25%")
    ap.add_argument("--out", default="storage_img/voice.pak")
    args = ap.parse_args()

    asyncio.run(build_pack(Path(args.out), args.voice, args.rate))


if __name__ == "__main__":
    main()
