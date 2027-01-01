#!/usr/bin/env python3
"""
Upload / manage files on FoloPlay /storage over USB-Serial/JTAG without reflashing.

Usage:
  tools/upload.py ls                         # List files in /storage
  tools/upload.py rm sunset.jpg              # Delete a file in /storage
  tools/upload.py photo.jpg anim.gif         # Upload one or more files
  tools/upload.py storage_img/GALLERY.elf    # Hot-update an ELF app
  tools/upload.py --run GALLERY              # Launch an ELF app on device

Optional flags:
  -p, --port /dev/cu.usbmodem2201            # Override serial port (auto-detected)
  -n, --name custom.jpg                      # Remote filename (single-file upload)
"""

import argparse
import glob
import os
import struct
import sys
import time
import zlib

try:
    import serial
except ImportError:
    print("pyserial not found. Run with: uv run --with pyserial python3 tools/upload.py ...", file=sys.stderr)
    sys.exit(1)


def find_port() -> str:
    for pat in ("/dev/cu.usbmodem2201", "/dev/cu.usbmodem*", "/dev/ttyACM*"):
        matches = sorted(glob.glob(pat))
        if matches:
            return matches[0]
    raise RuntimeError("No FoloPlay USB serial port found. Specify with --port.")


def read_fs_line(ser: serial.Serial, timeout: float = 5.0) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        raw = ser.readline()
        if not raw:
            continue
        line = raw.decode(errors="replace").strip()
        pos = line.find("@FS:")
        if pos >= 0:
            return line[pos:]
    raise TimeoutError("Timed out waiting for @FS: response from FoloPlay")


def cmd_ls(ser: serial.Serial) -> None:
    ser.reset_input_buffer()
    ser.write(b"\r\nfs ls\r\n")
    ser.flush()

    used = total = 0
    files = []
    while True:
        line = read_fs_line(ser, timeout=3.0)
        if line.startswith("@FS:INFO "):
            parts = line.split()
            used, total = int(parts[1]), int(parts[2])
        elif line.startswith("@FS:FILE "):
            parts = line.split(None, 2)
            files.append((parts[2], int(parts[1])))
        elif line == "@FS:END":
            break
        elif line.startswith("@FS:ERR"):
            raise RuntimeError(line)

    files.sort()
    print(f"/storage: {used / 1024:.1f} KB / {total / 1024:.1f} KB used ({(total - used) / 1024:.1f} KB free)")
    for name, sz in files:
        print(f"  {sz:8d} B  {name}")


def cmd_rm(ser: serial.Serial, name: str) -> None:
    ser.reset_input_buffer()
    ser.write(f"\r\nfs rm {name}\r\n".encode())
    ser.flush()
    line = read_fs_line(ser, timeout=3.0)
    if line.startswith("@FS:OK"):
        print(f"Deleted {name}")
    else:
        raise RuntimeError(line)


def cmd_put(ser: serial.Serial, local_path: str, remote_name: str) -> None:
    data = open(local_path, "rb").read()
    total = len(data)
    if total == 0:
        raise ValueError(f"Empty file: {local_path}")
    if len(remote_name) > 30:
        raise ValueError(f"Remote filename too long (max 30 chars for SPIFFS): {remote_name}")

    expect_file_crc = zlib.crc32(data) & 0xFFFFFFFF

    ser.reset_input_buffer()
    ser.write(f"\r\nfs put {remote_name} {total}\r\n".encode())
    ser.flush()

    line = read_fs_line(ser, timeout=4.0)
    if not line.startswith("@FS:READY"):
        raise RuntimeError(f"Device rejected upload of '{remote_name}': {line}")
    chunk_sz = int(line.split()[1])

    t0 = time.monotonic()
    sent = 0
    while sent < total:
        chunk = data[sent:sent + chunk_sz]
        clen = len(chunk)
        ccrc = zlib.crc32(chunk) & 0xFFFFFFFF
        pkt = b"\xAA\x55" + struct.pack("<HI", clen, ccrc) + chunk

        for attempt in range(5):
            ser.write(pkt)
            ser.flush()
            resp = read_fs_line(ser, timeout=4.0)
            if resp.startswith("@FS:ACK "):
                sent = int(resp.split()[1])
                break
            if resp.startswith("@FS:NAK"):
                if attempt == 4:
                    raise RuntimeError(f"Too many NAK retries at offset {sent}: {resp}")
                continue
            raise RuntimeError(f"Upload failed at offset {sent}: {resp}")

        pct = sent * 100 // total
        dt = max(0.001, time.monotonic() - t0)
        kbps = (sent / 1024.0) / dt
        print(f"\r  {remote_name}: {sent}/{total} B ({pct:3d}%)  {kbps:5.1f} KB/s", end="", flush=True)

    done = read_fs_line(ser, timeout=5.0)
    if not done.startswith("@FS:DONE "):
        print()
        raise RuntimeError(f"Expected @FS:DONE, got: {done}")
    dev_crc = int(done.split()[1], 16)
    dt = max(0.001, time.monotonic() - t0)
    if dev_crc != expect_file_crc:
        print()
        raise RuntimeError(f"CRC mismatch! host={expect_file_crc:08x} device={dev_crc:08x}")
    print(f"\r  {remote_name}: {total} B OK (CRC32={dev_crc:08x}, {dt:.2f}s, {(total / 1024.0) / dt:.1f} KB/s)")


def main() -> None:
    ap = argparse.ArgumentParser(description="FoloPlay USB-Serial /storage file uploader")
    ap.add_argument("-p", "--port", default=None, help="Serial port (auto-detected if omitted)")
    ap.add_argument("-n", "--name", default=None, help="Remote filename (when uploading 1 file)")
    ap.add_argument("--run", default=None, help="Launch ELF app after command")
    ap.add_argument("args", nargs="*", help="'ls', 'rm <name>', or local file path(s) to upload")
    ns = ap.parse_args()

    port = ns.port or find_port()
    ser = serial.Serial(port, 115200, timeout=0.2)
    try:
        time.sleep(0.1)
        if not ns.args and not ns.run:
            cmd_ls(ser)
        elif ns.args and ns.args[0] == "ls":
            cmd_ls(ser)
        elif ns.args and ns.args[0] == "rm":
            for target in ns.args[1:]:
                cmd_rm(ser, target)
        else:
            if ns.name and len(ns.args) != 1:
                raise SystemExit("--name can only be used with a single file")
            for p in ns.args:
                rname = ns.name or os.path.basename(p)
                cmd_put(ser, p, rname)
        if ns.run:
            ser.write(f"\r\nelf run {ns.run}\r\n".encode())
            ser.flush()
            print(f"Launched {ns.run}")
    finally:
        ser.close()


if __name__ == "__main__":
    main()
