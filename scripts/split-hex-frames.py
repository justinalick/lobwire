#!/usr/bin/env python3
"""Write each line of a hex frame file (fixtures/binance/frames.hex) as its
own binary file, for use as a libFuzzer seed corpus.

  python3 scripts/split-hex-frames.py fixtures/binance/frames.hex seed-dir
"""

import os
import sys


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    with open(src, encoding="ascii") as f:
        for i, line in enumerate(f):
            line = line.strip()
            if line:
                with open(os.path.join(out, f"f{i:04d}"), "wb") as g:
                    g.write(bytes.fromhex(line))


if __name__ == "__main__":
    main()
