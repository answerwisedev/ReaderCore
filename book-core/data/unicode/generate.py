"""Generate sorted Unicode 17 vertical orientation ranges from a pinned input."""
import hashlib
from pathlib import Path
import sys

digest = "dcef09c3fb24d356b042569c328ec341efc5b53447700d799f2fb4834c3cd3cd"
data = Path(sys.argv[1]).read_bytes()
if hashlib.sha256(data).hexdigest() != digest:
    raise SystemExit("Expected the unmodified Unicode 17 VerticalOrientation.txt")
rows = []
for line in data.decode().splitlines():
    code = line.split("#")[0].strip()
    if not code:
        continue
    span, kind = map(str.strip, code.split(";"))
    start, end = int(span.split("..")[0], 16), int(span.split("..")[-1], 16)
    if kind == "R":
        continue  # default
    if rows and start == rows[-1][1] + 1 and rows[-1][2] == kind:
        rows[-1][1] = end
    else:
        rows.append([start, end, kind])
out = Path(__file__).with_name("orientation.inc")
out.write_text("// Generated from Unicode 17 VerticalOrientation.txt. See LICENSE.txt.\n" +
               "".join(f"{{0x{a:X}, 0x{b:X}, Orientation::{k}}},\n" for a,b,k in rows))
