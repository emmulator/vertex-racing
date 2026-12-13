#!/bin/sh
# Create the repository's .venv and install pygame-ce for tools/engine/vr_play.py.
# SDL ships inside the pygame-ce wheel, so no system SDL development files are
# needed.  Safe to run again; the gate does.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$ROOT"
if [ ! -x .venv/bin/python ]; then
    python3 -m venv .venv
fi
.venv/bin/python -m pip install --disable-pip-version-check --quiet pygame-ce
.venv/bin/python -c 'import pygame; print("pygame-ce", pygame.version.ver)'
