#!/usr/bin/env bash
# Runs the host unit tests. The linux target's FreeRTOS port never exits,
# so run under timeout and judge by Unity's OK/FAIL summary line.
set -euo pipefail

cd "$(dirname "$0")"

BINARY="build/esp32_s3_meter_host_tests.elf"
if [ ! -x "$BINARY" ]; then
    echo "error: $BINARY not built -- run: idf.py --preview set-target linux && idf.py build" >&2
    exit 1
fi

output=$(timeout 10 "$BINARY" || true)
echo "$output"

if echo "$output" | grep -qE '^OK$'; then
    exit 0
fi

echo "error: tests did not report OK" >&2
exit 1
