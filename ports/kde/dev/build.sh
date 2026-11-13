#!/usr/bin/env bash
# Build the KWin effect.
#
#   ULTRABOLIC_BUILD=/path/to/build ports/kde/dev/build.sh
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
BUILD=${ULTRABOLIC_BUILD:-$ROOT/build-kde}

cmake -S "$ROOT/ports/kde" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD"

echo "built $BUILD/bin/ultrabolic.so"
