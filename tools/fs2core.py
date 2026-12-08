#!/usr/bin/env python3
"""Convert a Gowin .fs bitstream to a tangLoader core file (.tlc) and
optionally upload it to the S3 over WiFi.

Core file (must match main/core_image.h and the web page's fsToCore):
  128-byte header, then the configuration bits raw-deflate compressed.
  Configuration bits = every non-comment .fs line concatenated, packed 8 bits
  per byte, MSB first (file bit order).

Usage:
  fs2core.py core.fs --name NAME [-o out.tlc]
  fs2core.py core.fs --name NAME --upload http://tangloader.local [--id 0]
            [--types a26,bin] [--db "Atari - 2600"] [--sys "Atari 2600"]

--types: the file extensions the core opens (docs/CORE_PROTOCOL.md section 7);
--db: the libretro system name for ROM info. Both are stored next to the core
on the S3 (not in the .tlc) and only sent with --upload; leaving them out keeps
what a replaced core had (a new slot starts with none).
"""
import argparse
import struct
import sys
import urllib.parse
import urllib.request
import zlib

CORE_MAGIC = 0x32434C54  # "TLC2"
FMT_DEFLATE = 1
IDCODES = {"GW2AR-18": 0x0000081B, "GW2A-18": 0x0000081B}


def parse_fs(path):
    hdr, bits = {}, []
    with open(path, "r", encoding="ascii") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            if line.startswith("//"):
                if ":" in line:
                    k, v = line[2:].split(":", 1)
                    hdr[k.strip()] = v.strip()
                continue
            if set(line) - {"0", "1"}:
                sys.exit(f"{path}:{n}: not a bitstream line")
            if len(line) % 8:
                sys.exit(f"{path}:{n}: line length {len(line)} is not a multiple of 8")
            bits.append(line)
    s = "".join(bits)
    return hdr, int(s, 2).to_bytes(len(s) // 8, "big")


def build_core(fs_path, name):
    hdr, data = parse_fs(fs_path)
    if hdr.get("Encryption", "OFF") != "OFF":
        sys.exit("encrypted bitstreams are not supported")
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    comp = c.compress(data) + c.flush()
    checksum = int(hdr.get("CheckSum", "0"), 16)
    usercode = int(hdr.get("UserCode", hdr.get("CheckSum", "0")), 16)
    header = struct.pack(
        "<8I64s32s",
        CORE_MAGIC, len(data), zlib.crc32(data), checksum, usercode,
        IDCODES.get(hdr.get("Device", ""), 0), len(comp), FMT_DEFLATE,
        name.encode()[:63], hdr.get("Created Time", "").encode()[:31],
    )
    assert len(header) == 128
    print(f"{fs_path}: {hdr.get('Device')} {len(data)} bytes -> {len(comp)} compressed, "
          f"checksum {checksum:#06x}, usercode {usercode:#010x}, crc32 {zlib.crc32(data):#010x}")
    return header + comp


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("fs")
    ap.add_argument("--name", required=True)
    ap.add_argument("-o", "--out")
    ap.add_argument("--upload", metavar="URL", help="e.g. http://tangloader.local")
    ap.add_argument("--id", type=int, help="core id to store as (replaces); default: next free")
    ap.add_argument("--types", help="file extensions it opens, e.g. nes or a26,bin (with --upload)")
    ap.add_argument("--db", help='libretro system name for ROM info, e.g. "Atari - 2600" (with --upload)')
    ap.add_argument("--sys", help='system on the TV home screen, e.g. "Atari 2600"; without it a new core is a '
                    'test build, off the home screen (with --upload)')
    a = ap.parse_args()
    if (a.types is not None or a.db is not None or a.sys is not None) and not a.upload:
        sys.exit("--types/--db/--sys are stored on the S3: use them with --upload")

    core = build_core(a.fs, a.name)
    if a.out or not a.upload:
        out = a.out or f"{a.name}.tlc"
        with open(out, "wb") as f:
            f.write(core)
        print(f"wrote {out} ({len(core)} bytes)")
    if a.upload:
        q = {k: v for k, v in (("id", a.id), ("types", a.types), ("db", a.db), ("sys", a.sys)) if v is not None}
        url = a.upload.rstrip("/") + "/api/cores" + ("?" + urllib.parse.urlencode(q, quote_via=urllib.parse.quote) if q else "")
        req = urllib.request.Request(url, data=core, method="POST",
                                     headers={"Content-Type": "application/octet-stream", "X-TangLoader": "1"})
        try:
            with urllib.request.urlopen(req, timeout=120) as r:
                print(r.read().decode())
        except urllib.error.HTTPError as e:
            sys.exit(f"upload failed: {e.code} {e.read().decode()}")


if __name__ == "__main__":
    main()
