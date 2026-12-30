"""Store the same public roots as DER to avoid PEM decoding on the ESP8266."""
from pathlib import Path
import ssl

root = Path(__file__).resolve().parents[1]
certs = {
    # https://letsencrypt.org/certs/isrgrootx1.pem
    "NARODMON_CA": "isrg-root-x1.crt",
    # https://support.globalsign.com/ca-certificates/root-certificates/globalsign-root-certificates
    "UGMS_CA": "globalsign-r6.crt",
}
header = "#pragma once\n"
for name, filename in certs.items():
    pem = (root / "scripts/certs" / filename).read_text(encoding="ascii")
    der = ssl.PEM_cert_to_DER_cert(pem)
    if ssl.DER_cert_to_PEM_cert(der).strip() != pem.strip():
        raise ValueError(f"Unexpected certificate contents in {filename}")
    header += f"static const uint8_t {name}[] PROGMEM = {{\n"
    header += "".join(",".join(map(str, der[i:i+32])) + ",\n" for i in range(0, len(der), 32))
    header += "};\n"

target = root / "src/EspNixie/Trust.generated.h"
if not target.exists() or target.read_text() != header:
    target.write_text(header)
