#!/usr/bin/env bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Downloads the small real models the engine tests use into models/ (or $1),
# and checks them. Linux, macOS and Windows (MSYS2).
set -euo pipefail
dir=${1:-models}
mkdir -p "$dir" && cd "$dir"
get() {  # file url sha256
  [ -f "$1" ] || curl -fsSL --retry 3 -o "$1" "$2"
  if command -v sha256sum >/dev/null; then sum=$(sha256sum "$1"); else sum=$(shasum -a 256 "$1"); fi
  [ "${sum%% *}" = "$3" ] || { echo "$1: wrong checksum" >&2; rm -f "$1"; exit 1; }
}
get ggml-base-q5_1.bin https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base-q5_1.bin \
  422f1ae452ade6f30a004d7e5c6a43195e4433bc370bf23fac9cc591f01a8898
get ggml-silero-v6.2.0.bin https://huggingface.co/ggml-org/whisper-vad/resolve/main/ggml-silero-v6.2.0.bin \
  2aa269b785eeb53a82983a20501ddf7c1d9c48e33ab63a41391ac6c9f7fb6987
get Qwen3-0.6B-Q8_0.gguf https://huggingface.co/Qwen/Qwen3-0.6B-GGUF/resolve/main/Qwen3-0.6B-Q8_0.gguf \
  9465e63a22add5354d9bb4b99e90117043c7124007664907259bd16d043bb031
