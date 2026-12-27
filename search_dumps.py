"""Usage: python search_dumps.py <folder with probe_*.bin> "Map title" "Gametype title" ..."""
import sys
from pathlib import Path

folder, terms = Path(sys.argv[1]), sys.argv[2:]
previous = None
for path in sorted(folder.glob("probe_*.bin"), key=lambda p: int(p.name.split("_")[1])):
    data = path.read_bytes()
    print(f"\n{path.name} ({len(data)} bytes, {sum(map(bool, data))} nonzero)")
    for term in terms:
        for enc in ("utf-16-le", "utf-16-be", "utf-8"):
            needle, at = term.encode(enc), 0
            while (at := data.find(needle, at)) != -1:
                print(f"  '{term}' as {enc} at 0x{at:X}")
                at += 1
    if previous is not None:
        print(f"  bytes changed since previous dump: {sum(a != b for a, b in zip(previous, data))}")
    previous = data
