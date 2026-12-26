#!/usr/bin/env python3
"""Pack a self-contained settings page into program flash."""
import gzip
from pathlib import Path
root = Path(__file__).resolve().parents[1]
html = (root / "web/index.html").read_bytes()
blob = gzip.compress(html, compresslevel=9, mtime=0)
header = "#pragma once\nstatic const uint8_t UI[] PROGMEM = {\n"
header += "".join(",".join(map(str, blob[i:i+32])) + ",\n" for i in range(0,len(blob),32))
target = root / "src/EspNixie/Ui.generated.h"
header += "};\n"
if not target.exists() or target.read_text() != header:
    target.write_text(header)
print(f"UI: {len(html)} bytes -> {len(blob)} bytes in flash")
