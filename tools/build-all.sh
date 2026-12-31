#!/usr/bin/env bash
# Iris'i desteklenen çiplerin hepsi için derler (çıktı: build/<çip>/). Arduino core esp32:esp32 3.3.12.
set -euo pipefail
CLI="${ARDUINO_CLI:-arduino-cli}"
cd "$(dirname "$0")/.."
for chip in esp32c3 esp32s3 esp32; do
  extra=""
  [ "$chip" = esp32c3 ] && extra=",CDCOnBoot=cdc"
  [ "$chip" = esp32s3 ] && extra=",CDCOnBoot=cdc"
  echo "== $chip"
  "$CLI" compile --fqbn "esp32:esp32:${chip}:PartitionScheme=default${extra}" firmware/iris --warnings none \
    --output-dir "build/${chip}" | grep -E "Sketch uses|error"
done
