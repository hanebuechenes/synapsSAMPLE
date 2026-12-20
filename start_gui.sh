#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
GUI_SCRIPT="$SCRIPT_DIR/tools/synaps_sample_gui.py"
BUILD_DIR="$SCRIPT_DIR/build"
CLI_BIN="$BUILD_DIR/synapssample_cli"

cd "$SCRIPT_DIR"

if [[ "${1:-}" == "--build" ]] || [[ ! -x "$CLI_BIN" ]]; then
  cmake --build "$BUILD_DIR" -j"$(nproc)"
fi

if [[ "${1:-}" == "--legacy" ]]; then
  GUI_SCRIPT="$SCRIPT_DIR/gui/synapssample_gui.py"
fi

if [[ -z "${DISPLAY:-}" && -z "${WAYLAND_DISPLAY:-}" ]]; then
  echo "Fehler: Keine GUI-Session (DISPLAY / WAYLAND_DISPLAY fehlt)." >&2
  exit 1
fi

exec python3 "$GUI_SCRIPT"
