"""Initialize the menu text RAM for the 64 × 18 power-on grid."""
from pathlib import Path
import sys

def generate(folder):
    chars = bytearray(8192)
    attrs = bytearray(8192)
    # Only the visible grid. The controller's first normal screen replaces it.
    for row, text, color in [
        (6, 'tangLoader', 0x0b),
        (8, 'Waiting for the controller...', 0x0f),
        (10, 'Check controller power and connection.', 0x07),
    ]:
        start = 128 * row + (64 - len(text)) // 2
        chars[start:start+len(text)] = text.encode('ascii')
        attrs[start:start+len(text)] = bytes([color]) * len(text)
    for name, data in [('chars', chars), ('attrs', attrs)]:
        (folder / ('startup_' + name + '.hex')).write_text(''.join(f'{v:02x}\n' for v in data))

if __name__ == '__main__':
    generate(Path(sys.argv[1]))
