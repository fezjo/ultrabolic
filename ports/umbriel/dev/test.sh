#!/usr/bin/env bash
# Run Umbriel's unit tests in the port's build directory.
#
#   test.sh            all unit tests
#   test.sh <name...>  pass names to meson test

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$here/../../.." && pwd)

UMBRIEL_DIR=${UMBRIEL_DIR:-$root/../umbriel}
UMBRIEL_BUILD_DIR=${UMBRIEL_BUILD_DIR:-$UMBRIEL_DIR/build}

if [ ! -f "$UMBRIEL_BUILD_DIR/build.ninja" ]; then
  "$here/build.sh" --setup
fi

# The port's default build keeps tests out of the default target set.
meson configure "$UMBRIEL_BUILD_DIR" -Dtests=enabled >/dev/null
# Use ninja directly for the alias target: `meson compile` expects a project-scoped
# target name and rejects the bare `unit-tests` alias.
ninja -C "$UMBRIEL_BUILD_DIR" unit-tests
meson test -C "$UMBRIEL_BUILD_DIR" --print-errorlogs "$@"
