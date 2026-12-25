#!/usr/bin/env bash
set -euo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

if ! command -v emcmake >/dev/null 2>&1; then
  if [[ -f "${HOME}/emsdk/emsdk_env.sh" ]]; then
    # shellcheck disable=SC1091
    source "${HOME}/emsdk/emsdk_env.sh" >/dev/null 2>&1
  fi
fi

if ! command -v emcmake >/dev/null 2>&1; then
  echo "Emscripten is required to build hazar-cst.js and hazar-cst.wasm." >&2
  echo "Install the Emscripten SDK or load it first (for example: source ~/emsdk/emsdk_env.sh)." >&2
  exit 1
fi

generator=()
if command -v ninja >/dev/null 2>&1; then
  generator=(-G Ninja)
fi

emcmake cmake -S "${root}" -B "${root}/build/wasm" "${generator[@]}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DHAZAR_WASM=ON
cmake --build "${root}/build/wasm" --target hazar_cst_wasm
