#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
"""Validate a recovered/packaged TLC2 core; print metadata and strong hashes.
Does not upload, load, or flash anything. CRC identifies payload integrity;
SHA-256 identifies exact bytes. Neither establishes matching source code.
"""
import hashlib
import json
from pathlib import Path
import struct
import sys
import zlib


def inspect(data):
    if len(data)<128: raise ValueError('truncated header')
    magic,size,crc,checksum,usercode,idcode,compressed,fmt,name,date=struct.unpack('<8I64s32s',data[:128])
    if magic!=0x32434c54 or not 0<size<=4*1024*1024: raise ValueError('invalid core header/size')
    body=data[128:]
    if len(body)!=compressed: raise ValueError('stored length mismatch')
    if fmt==1:
        stream=zlib.decompressobj(-15)
        payload=stream.decompress(body,size+1)
        if not stream.eof or stream.unused_data or stream.unconsumed_tail:raise ValueError('invalid deflate stream/length')
    elif fmt==0: payload=body
    else:raise ValueError('unsupported core format')
    if len(payload)!=size or zlib.crc32(payload)!=crc:raise ValueError('payload size/CRC mismatch')
    return {'name':name.split(b'\0')[0].decode('utf-8'),'created':date.split(b'\0')[0].decode('ascii'),
            'payload_size':size,'crc32':f'{crc:08x}','checksum':f'{checksum:08x}',
            'usercode':f'{usercode:08x}','idcode':f'{idcode:08x}',
            'tlc_sha256':hashlib.sha256(data).hexdigest(),
            'payload_sha256':hashlib.sha256(payload).hexdigest()}

if __name__=='__main__':
    if len(sys.argv)!=2:raise SystemExit('usage: check_tlc.py FILE.tlc')
    print(json.dumps(inspect(Path(sys.argv[1]).read_bytes()),indent=2))
