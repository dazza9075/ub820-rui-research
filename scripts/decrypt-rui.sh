#!/bin/bash
# Decrypt a Panasonic DP-UB820 RUI .js file.
# Scheme: AES-128-CBC, IV = 0, over the full 16-byte blocks, plus a CFB-style tail for the last partial block
# (the last <16 bytes are XORed with AES-ECB(key, last full ciphertext block)). The key is per file.
# 2026-12-04: now uses ruicrypt.py. The old `openssl enc -nopad` one-liner dropped every module's partial tail.
# Usage: decrypt-rui.sh <encrypted.js> <key-hex-32>      (plaintext to stdout)
set -e
[ $# -eq 2 ] || { echo "usage: $0 <encrypted.js> <key-hex-32>" >&2; exit 1; }
T=$(mktemp); trap 'rm -f "$T"' EXIT
python3 "$(dirname "$0")/ruicrypt.py" dec "$2" "$1" "$T" >/dev/null
cat "$T"
