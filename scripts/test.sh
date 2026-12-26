#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export ARDUINO_DIRECTORIES_USER="${ARDUINO_DIRECTORIES_USER:-$PWD/build/arduino}"
mkdir -p build
lib="$ARDUINO_DIRECTORIES_USER/libraries/ArduinoJson/src"
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined \
  -I"$lib" -Isrc/EspNixie tests/core.cpp src/EspNixie/HistoryObservation.cpp -o build/core
build/core
node tests/ui.cjs
python3 scripts/demo.py
