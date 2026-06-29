#!/bin/bash
# Capture reference frames from the current PS1 renderer (baseline for visual regression)
# Build with: cmake -B build -DCTR_VISUAL_TEST=ON && cmake --build build -j$(nproc)
# Then run this script from the project root.

set -e

OUTPUT_DIR="frames_reference"
rm -rf "$OUTPUT_DIR"

echo "[Visual Test] Capturing reference frames into $OUTPUT_DIR ..."
./build/ctr_native --capture-reference \
    --vt-interval 30 \
    --vt-max 20 \
    --vt-start 60

echo "[Visual Test] Done. Reference frames saved to $OUTPUT_DIR/"
ls "$OUTPUT_DIR"/*.png 2>/dev/null | wc -l | xargs -I{} echo "[Visual Test] {} frames captured."
