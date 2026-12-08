# tangLoader platform: third-party parts in every core

Each core's bitstream also contains these parts of the tangLoader platform
fabric (../tangLoader/fabric). They are copyleft: their copyright notices
are kept here and in the source, and their source is available with the
platform's.

## USB full-speed host (fabric/usb/vendor/usbh_sie.v, usbh_crc5.v, usbh_crc16.v)

Ultra-Embedded.com, GPL-2.0-or-later (license text:
fabric/usb/vendor/LICENSE.host). Taken from JSJ-DOSPGA-1.0 with its
fixes; tangLoader adds a clock enable (tools/add_ce.py). From
usbh_sie.v:

                        USB Full Speed Host
                              V0.6
                        Ultra-Embedded.com
                        Copyright 2015-2020
    
                    Email: admin@ultra-embedded.com
    
                            License: GPL
    If you would like a version with a more permissive license for
    use in closed source commercial applications please contact me
    for details.
    -----------------------------------------------------------------
    
    This file is open source HDL; you can redistribute it and/or 
    modify it under the terms of the GNU General Public License as 
    published by the Free Software Foundation; either version 2 of 
    the License, or (at your option) any later version.
    
    This file is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
    
    You should have received a copy of the GNU General Public 
    License along with this file; if not, write to the Free Software
    Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307
    USA

## USB full-speed PHY (fabric/usb/vendor/usb_fs_phy.v)

Ultra-Embedded.com, LGPL-2.1-or-later (license text:
fabric/usb/vendor/LICENSE.phy), with the same changes as the host:

                        USB Full Speed (12mbps) Phy
                                 V0.2
                           Ultra-Embedded.com
                             Copyright 2015
    
                    Email: admin@ultra-embedded.com
    
                            License: LGPL
    -----------------------------------------------------------------
    
    This source file may be used and distributed without         
    restriction provided that this copyright statement is not    
    removed from the file and that any derivative work contains  
    the original copyright notice and the associated disclaimer. 
    
    This source file is free software; you can redistribute it   
    and/or modify it under the terms of the GNU Lesser General   
    Public License as published by the Free Software Foundation; 
    either version 2.1 of the License, or (at your option) any   
    later version.
    
    This source is distributed in the hope that it will be       
    useful, but WITHOUT ANY WARRANTY; without even the implied   
    warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR      
    PURPOSE.  See the GNU Lesser General Public License for more 
    details.
    
    You should have received a copy of the GNU Lesser General    
    Public License along with this source; if not, write to the 
    Free Software Foundation, Inc., 59 Temple Place, Suite 330, 
    Boston, MA  02111-1307  USA

## Menu and in-game font assets

The generated font family is **tangLoader Console**, derived from Terminus
Font 4.49.1 normal-weight BDF sources by Dimitar Toshkov Zhekov. Font data
remains under SIL OFL-1.1; retain TERMINUS-OFL.txt with binaries and sources.
Unmodified sources and conversion details are in fabric/osd/terminus/.
Rebuild both assets with tools/build_fonts.py.

font8x16.hex is shared by the menu and game-core OSDs. font12x24.hex is used
only by the menu. The original reserved name identifies the upstream source;
it is not the name of our converted font. DOSPGA's separate text-ROM and
BIOS graphics font tables are not changed by these shared OSD assets.

## DOSPGA font tables

DOSPGA's 8x16 text ROM now uses tangLoader Console / Terminus under OFL-1.1.
Its 8x8 BIOS graphics and CGA tables use Unscii regular, by Viznut, upstream
commit 257b4dfeb50651510fe8b9cf4f151a148a4490e4 (public domain/CC0).
Four missing symbols use CC0 supplements: three original JSJ Designs LLC
geometric drawings and a mirrored native Unscii not sign.
See DOSPGA's 186Code/BIOS/fonts/README.txt, source hex, supplements, and
UNSCII-CC0.txt. No inherited ROM-font fallback is used in these tables.
