#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"

if ! command -v docker >/dev/null 2>&1; then
  echo "[ERROR] Docker not found. Install Docker Desktop or Docker Engine first." >&2
  exit 1
fi

echo "Building Docker toolchain image (first run only)..."
docker build -t mgs1-3ds-builder .

echo "Running MGS1 3DS build inside Docker..."
docker run --rm -u "$(id -u):$(id -g)" -v "$(pwd):/work" mgs1-3ds-builder "$@"
