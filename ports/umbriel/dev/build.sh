#!/usr/bin/env bash
# Build the Umbriel checkout used by the ultrabolic port.
#
#   build.sh                 build (configure first if needed)
#   build.sh --setup         force a meson reconfigure before building
#   build.sh <ninja targets> pass extra targets through
#
# UMBRIEL_DIR and UMBRIEL_BUILD_DIR override the paths. When the distro has no
# nlohmann_json, the local pkg-config shim at UMBRIEL_PKG_CONFIG_PATH (default
# /tmp/opencode/pkgconfig) is used if present.

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$here/../../.." && pwd)

UMBRIEL_DIR=${UMBRIEL_DIR:-$root/../umbriel}
UMBRIEL_BUILD_DIR=${UMBRIEL_BUILD_DIR:-$UMBRIEL_DIR/build}
UMBRIEL_PKG_CONFIG_PATH=${UMBRIEL_PKG_CONFIG_PATH:-/tmp/opencode/pkgconfig}

setup=false
if [ "${1:-}" = "--setup" ]; then
  setup=true
  shift
fi

if [ ! -f "$UMBRIEL_BUILD_DIR/build.ninja" ] || [ "$setup" = true ]; then
  if ! pkg-config --exists nlohmann_json 2>/dev/null && [ -d "$UMBRIEL_PKG_CONFIG_PATH" ]; then
    export PKG_CONFIG_PATH=$UMBRIEL_PKG_CONFIG_PATH${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
  fi
  meson setup "$UMBRIEL_BUILD_DIR" "$UMBRIEL_DIR" --buildtype=release
fi

ninja -C "$UMBRIEL_BUILD_DIR" "$@"
