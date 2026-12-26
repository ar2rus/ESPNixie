import gzip, hashlib, pathlib
out = pathlib.Path("build")
firmware = (out / "ESPNixie.bin").read_bytes()
compressed = gzip.compress(firmware, compresslevel=9, mtime=0)
(out / "ESPNixie.bin.gz").write_bytes(compressed)
# Reserve one extra sector on the smallest supported FLASH_MAP_NO_FS target.
available = 0xFB000 - ((len(firmware)+4095)//4096 + 1)*4096
print(f"Firmware {len(firmware)}, compressed {len(compressed)}, 1 MiB OTA budget {available} bytes")
if len(compressed) > available:
    raise SystemExit("Compressed OTA will not fit the 1M layout")
(out / "SHA256SUMS").write_text("".join(
    hashlib.sha256(p.read_bytes()).hexdigest()+"  "+p.name+"\n" for p in sorted(out.glob("ESPNixie.bin*"))))
