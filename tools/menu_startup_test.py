"""Check Gowin's actual 2-bit text RAM initialization against the power-on cells."""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
netlist, = (root / 'impl/gwsynthesis').glob('*.vg')
text = netlist.read_text()
for plane, target in [('chr', 'chars'), ('att', 'attrs')]:
    data = bytearray(8192)
    cells = re.findall(fr"defparam {plane}_mem_{plane}_mem_0_(\d+)_s\.INIT_RAM_([0-9a-fA-F]+)=256'h([0-9a-fA-F]+);", text)
    assert cells, plane
    for bank, page, value in cells:
        bits = int(value, 16)
        for i in range(128):
            data[int(page, 16)*128+i] |= ((bits >> (2*i)) & 3) << (2*int(bank))
    expected = bytes.fromhex((root / ('startup_'+target+'.hex')).read_text())
    assert data == expected, plane
    if plane == 'chr':
        assert b'Waiting for the controller...' in data and b'Check controller power and connection.' in data
    print('PASS',plane,len(data),'synthesized startup bytes')
