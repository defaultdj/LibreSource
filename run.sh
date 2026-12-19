#!/usr/bin/env sh
set -eu

if [ "$#" -gt 1 ]; then
    echo "Usage: ./run.sh [path-to-source-game-or-game-folder]" >&2
    echo 'Example: ./run.sh "$HOME/.steam/steam/steamapps/common/Half-Life 2"' >&2
    echo "Without a path, the graphical launcher asks you to choose a game folder." >&2
    exit 2
fi

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BUILD_DIR=${LIBRESOURCE_BUILD_DIR:-"$ROOT/build"}

cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" --config Release --parallel
if [ "$#" -eq 1 ]; then
    exec "$BUILD_DIR/libresource" launch "$1"
else
    exec "$BUILD_DIR/libresource" gui
fi
