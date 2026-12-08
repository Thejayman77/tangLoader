# tangLoader NES: third-party notices

The NES core is GPL-3.0. It is NESTang v0.12 by nand2mario
(https://github.com/nand2mario/nestang, GPL-3.0, COPYING) adapted for
tangLoader by JSJ Designs LLC (jsj/). Besides the platform parts in
Platform.md, its bitstream contains:

- NESTang's sources (src/): nand2mario, GPL-3.0.
- The NES machine (src/nes.v, ppu.v, compat.v and others): fpganes,
  Copyright (c) 2012-2013 Ludvig Strigeus, "GPL Licensed".
- The APU and mapper code by Kitrinx (src/apu.v: "This code is GPLv3";
  src/cart.sv, src/mappers/Sunsoft.sv).
- The 6502 CPU, T65 (src/t65/), under the BSD-style license below, which
  requires this notice with any synthesized form.

## T65 6502 CPU (src/t65/T65.v, T65_ALU.v, T65_MCode.v, T65_Pack.v)

    FPGAARCADE SVN: $Id: T65.vhd 1347 2015-05-27 20:07:34Z wolfgang.scherr $
    
    Copyright (c) 2002...2015
                  Daniel Wallner (jesus <at> opencores <dot> org)
                  Mike Johnson   (mikej <at> fpgaarcade <dot> com)
                  Wolfgang Scherr (WoS <at> pin4 <dot> at>
                  Morten Leikvoll ()
    
    All rights reserved
    
    Redistribution and use in source and synthezised forms, with or without
    modification, are permitted provided that the following conditions are met:
    
    Redistributions of source code must retain the above copyright notice,
    this list of conditions and the following disclaimer.
    
    Redistributions in synthesized form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.
    
    Neither the name of the author nor the names of other contributors may
    be used to endorse or promote products derived from this software without
    specific prior written permission.
    
    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
    AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
    THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
    PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE
    LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
    CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
    SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
    INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
    CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
    ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
    POSSIBILITY OF SUCH DAMAGE.
