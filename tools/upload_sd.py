#!/usr/bin/env python3
"""Upload SD payload files to the player over the USB-Serial/JTAG shell.

Usage:
    python tools/upload_sd.py --port COM6
    python tools/upload_sd.py --port COM6 --only fonts/full.ttf

The device command is putb64.  Data is sent as 76-column base64 lines in
small batches; the device installs the USB-Serial/JTAG driver only while the
transfer is active and drops out after a 5 s idle timeout.
"""
import argparse
import base64
import os
import re
import serial
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FILES = [
    ("sd_card/fonts/full.ttf", "/sdcard/fonts/full.ttf"),
    ("sd_card/ime/char_dict.txt", "/sdcard/ime/char_dict.txt"),
    ("sd_card/ime/phrase_dict.txt", "/sdcard/ime/phrase_dict.txt"),
    ("sd_card/ime/assoc.txt", "/sdcard/ime/assoc.txt"),
    ("sd_card/ime/shuangpin_xiaohe.txt", "/sdcard/ime/shuangpin_xiaohe.txt"),
]


def read_until(ser, token, timeout):
    end = time.time() + timeout
    buf = b""
    while time.time() < end:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
            if token in buf:
                return buf
    return buf


def upload(ser, local, remote, initial_offset=0):
    data = open(local, "rb").read()
    total = len(data)
    print(f"{remote}: {total} bytes", flush=True)
    offset = initial_offset
    for attempt in range(5):
        if offset > total:
            print("  bad offset", flush=True)
            return False
        tail = data[offset:]
        print(f"  attempt {attempt + 1} from {offset}", flush=True)
        ser.write(f"putb64 {remote} {total} - {offset}\r\n".encode())
        ser.flush()
        reply = read_until(ser, b"READY", 10)
        if b"READY" not in reply:
            print("  no READY:", reply[-200:], flush=True)
            time.sleep(1)
            continue

        b64 = base64.b64encode(tail).decode()
        lines = [b64[i:i + 76] for i in range(0, len(b64), 76)]
        started = time.time()
        for i in range(0, len(lines), 64):
            batch = lines[i:i + 64]
            ser.write(("\r\n".join(batch) + "\r\n").encode())
            ser.flush()
            time.sleep(0.1)
            if (i // 64) % 200 == 0 and i:
                print(f"  {offset + i * 57}/{total}", flush=True)
        reply = read_until(ser, b"OK", 120)
        if b"OK" not in reply:
            reply += read_until(ser, b"OK", 60)
        print(f"  {'OK' if b'OK' in reply else 'NO OK'} ({time.time() - started:.1f}s)",
              flush=True)
        if b"OK" in reply:
            time.sleep(1.0)
            return True
        print("  tail:", reply[-300:], flush=True)
        m = re.search(rb"FAILED (\d+)/(\d+)", reply)
        if m:
            new_offset = int(m.group(1))
            if new_offset > offset:
                offset = new_offset
                time.sleep(1.0)
                continue
        break
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM6")
    ap.add_argument("--only", help="substring of the local path")
    ap.add_argument("--offset", type=int, default=0,
                    help="resume a single file from this byte offset")
    args = ap.parse_args()

    ser = serial.Serial()
    ser.port = args.port
    ser.baudrate = 115200
    ser.timeout = 0.2
    ser.write_timeout = 20
    ser.dtr = False
    ser.rts = False
    ser.open()
    time.sleep(8.0)
    ser.reset_input_buffer()

    try:
        for local, remote in FILES:
            if args.only and args.only not in local:
                continue
            upload(ser, os.path.join(ROOT, local), remote,
                   args.offset if args.only else 0)
        ser.write(b"ls /sdcard/fonts\r\n")
        time.sleep(1)
        print(ser.read(8192).decode("utf-8", "replace"))
        ser.write(b"ls /sdcard/ime\r\n")
        time.sleep(1)
        print(ser.read(8192).decode("utf-8", "replace"))
    finally:
        ser.close()


if __name__ == "__main__":
    main()
