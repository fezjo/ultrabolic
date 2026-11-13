#!/usr/bin/env bash
# Install the effect into the per-user Qt plugin path, so a Plasma session can
# load it without touching /usr. Append that path to QT_PLUGIN_PATH unless the
# session already does so.
#
#   ports/kde/dev/install-user.sh
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
BUILD=${ULTRABOLIC_BUILD:-$ROOT/build-kde}
DEST=${ULTRABOLIC_PLUGIN_DIR:-$HOME/.local/lib/qt6/plugins}
SOURCE=$BUILD/bin/ultrabolic.so

[ -f "$SOURCE" ] || {
    echo "missing $SOURCE; run: ports/kde/dev/build.sh" >&2
    exit 1
}

mkdir -p "$DEST/kwin/effects/plugins"
install -m 755 "$SOURCE" "$DEST/kwin/effects/plugins/ultrabolic.so"

echo "installed $DEST/kwin/effects/plugins/ultrabolic.so"
echo "launch Plasma with QT_PLUGIN_PATH=$DEST:/usr/lib/qt6/plugins"
