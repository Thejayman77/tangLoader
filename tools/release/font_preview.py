#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
"""Compare the current OSD font with Spleen 8x16. Preview only, no firmware edits.
Usage: font_preview.py SPLEEN.bdf OUTPUT.png
Missing CP437 triangle/right-angle glyphs use simple original geometric shapes.
"""
import struct
import sys
import zlib
from pathlib import Path


def bdf(path):
    lines = iter(Path(path).read_text().splitlines())
    out = {}
    for line in lines:
        if line.startswith('FONTBOUNDINGBOX '):
            w,h,x,y = map(int,line.split()[1:]); assert (w,h)==(8,16)
            asc=h+y
        if line.startswith('STARTCHAR '):
            enc=None; box=None
            for line in lines:
                if line.startswith('ENCODING '): enc=int(line.split()[1])
                if line.startswith('BBX '): box=list(map(int,line.split()[1:]))
                if line=='BITMAP':
                    rows=[]
                    for line in lines:
                        if line=='ENDCHAR': break
                        rows.append(line)
                    break
            bw,bh,bx,by=box; cell=[0]*16
            for y,hx in enumerate(rows):
                for x in range(bw):
                    px,py=bx+x,asc-by-bh+y
                    if 0<=px<8 and 0<=py<16 and int(hx,16) & (1<<(len(hx)*4-1-x)):
                        cell[py]|=1<<(7-px)
            out[enc]=cell
    return out


def candidate(path):
    glyphs=bdf(path)
    control='\x00☺☻♥♦♣♠•◘○◙♂♀♪♫☼►◄↕‼¶§▬↨↑↓→←∟↔▲▼'
    font=[]; missing=[]
    for c in range(256):
        cp=ord(control[c]) if c<32 else 0x2302 if c==127 else ord(bytes([c]).decode('cp437'))
        if c and cp not in glyphs: missing.append(c)
        font+=glyphs.get(cp,[0]*16)
    assert missing==[16,17,28], missing
    # Original geometric symbols; no pixels copied from the VGA font.
    right=[0]*16
    for y in range(3,12):
        width=5-abs(7-y)
        right[y]=sum(1<<(7-x) for x in range(2,2+width))
    font[16*16:17*16]=right
    font[17*16:18*16]=[int(f'{r:08b}'[::-1],2) for r in right]
    font[28*16:29*16]=[0]*5+[0x40]*5+[0x7e]+[0]*5
    font[16:32]=[255]+[0]*15  # existing menu divider convention
    return font


def main():
    new=candidate(sys.argv[1]); root=Path(__file__).resolve().parents[2]
    old=[int(x,16) for x in (root/'fabric/osd/font8x16.hex').read_text().split()]
    w,h=1280,690; pix=bytearray(bytes((20,24,32))*(w*h))
    def fill(x,y,ww,hh,col):
        for yy in range(y,min(y+hh,h)):
            for xx in range(x,min(x+ww,w)): pix[(yy*w+xx)*3:(yy*w+xx)*3+3]=bytes(col)
    def text(font,x,y,s,color=(232,235,240),scale=2):
        for c in s:
            c=ord(c)
            for yy,row in enumerate(font[c*16:c*16+16]):
                for xx in range(8):
                    if row & (128>>xx):fill(x+xx*scale,y+yy*scale,scale,scale,color)
            x+=8*scale
    for x,font,label in [(24,old,'CURRENT VGA'),(664,new,'SPLEEN CANDIDATE')]:
        text(old,x,20,label,(135,185,245))
        for y,s in [(80,'NES        37 games'),(124,'> Contra'),(164,'  Double Dragon II'),(204,'  Dr. Mario'),(260,'Save states'),(300,'Volume     74%'),(340,'A: Select   B: Back')]:text(font,x,y,s)
        text(old,x,410,'Symbols / borders',(135,185,245))
        text(font,x,452,''.join(map(chr,[16,17,24,25,30,31,179,196,218,191,192,217,201,187,200,188])))
        text(font,x,496,'0123456789 !? @#$%')
        text(font,x,540,'Aa Bb Mm Ww Il1 0O')
    text(old,24,620,'PREVIEW ONLY - same 8x16 cells, shown at 2x',(160,170,185))
    def chunk(t,d):return struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
    raw=b''.join(b'\0'+pix[y*w*3:(y+1)*w*3] for y in range(h))
    Path(sys.argv[2]).write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
    print('Preview generated; all 256 cells mapped, three original geometric fallbacks.')

if __name__=='__main__':main()
