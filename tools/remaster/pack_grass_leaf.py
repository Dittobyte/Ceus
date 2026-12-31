"""Pack a greyscale ground painting into a complete R8 mip chain."""
import argparse
from pathlib import Path

from PIL import Image


def pack(source, output):
    if source.resolve() == output.resolve():
        raise ValueError('Source and output must be different files')
    with Image.open(source) as image:
        if image.mode != 'L' or image.size != (1024, 1024):
            raise ValueError('Expected a 1024 by 1024 greyscale image')
        data = bytearray(image.tobytes())
        for level in range(1, 11):
            side = 1024 >> level
            mip = image.resize((side, side), Image.Resampling.BOX)
            data.extend(mip.tobytes())
    output.write_bytes(data)
    print(f'{output} ({len(data)} bytes, 11 R8 levels)')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='1024 by 1024 greyscale image')
    parser.add_argument('output', type=Path, help='destination .r8 file, overwritten if present')
    args = parser.parse_args()
    pack(args.source, args.output)
