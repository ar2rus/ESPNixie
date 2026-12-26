#!/usr/bin/env bash
# Install in an isolated sketchbook. Never replace a developer's existing libraries.
set -euo pipefail
cd "$(dirname "$0")/.."
dest="${ARDUINO_DIRECTORIES_USER:-$PWD/build/arduino}/libraries"
mkdir -p "$dest"
install_lib() {
  local name=$1 repo=$2 tag=$3 commit=$4 dir="$dest/$1"
  if [[ ! -e "$dir" ]]; then
    git -c advice.detachedHead=false clone -q --depth=1 --branch "$tag" "https://github.com/$repo.git" "$dir"
  fi
  if [[ "$(git -C "$dir" rev-parse HEAD)" != "$commit" ]]; then
    echo "$name at $dir does not match $tag" >&2
    exit 1
  fi
}
install_lib ArduinoJson bblanchon/ArduinoJson v7.4.3 77771d3c07668e01d8f52acb03910c1110bb373f
install_lib Adafruit_NeoPixel adafruit/Adafruit_NeoPixel 1.15.5 d514fc3beae85dd4c2b19781b93faa47bd6e996f
install_lib ESPAsyncTCP ESP32Async/ESPAsyncTCP v2.0.0 6aa552d9910515be08af4bda70a29714ddca3025
install_lib AsyncMqttClient marvinroger/async-mqtt-client v0.9.0 e9b3966cc181cc153affa5731a45c99c12d92f38
install_lib OneWire PaulStoffregen/OneWire v2.3.8 72249e22ef9092b0750e303d266199965a89e500
install_lib DallasTemperature milesburton/Arduino-Temperature-Control-Library v4.0.5 b548703ee8587482e3bb872454c616a3b0c27b1f
