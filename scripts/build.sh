#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export ARDUINO_DIRECTORIES_USER="${ARDUINO_DIRECTORIES_USER:-$PWD/build/arduino}"
python3 scripts/ui.py
python3 scripts/trust.py
mkdir -p build
# No %f in printf/scanf. ArduinoJson, strtof and Arduino String use their own
# conversions. Don't force both optional newlib formatters into the OTA image.
"${ARDUINO_CLI:-arduino-cli}" compile --fqbn esp8266:esp8266:generic:xtal=160,FlashMode=dout,eesz=autoflash,ip=lm2f,mmu=3216 \
  --build-property "build.float=" \
  --build-property "build.flash_size=${FLASH_HEADER:-1M}" --jobs 6 --build-path "$PWD/build/sketch" src/EspNixie
cp build/sketch/EspNixie.ino.bin build/ESPNixie.bin
python3 scripts/package.py
