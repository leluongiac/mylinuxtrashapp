#!/usr/bin/env bash
set -euo pipefail

rm -rf "${HOME}/.local/share/minimal-pomodoro"
rm -f "${HOME}/.local/bin/minimal-pomodoro"
rm -f "${HOME}/.local/share/applications/io.github.minimal.Pomodoro.desktop"
rm -f "${HOME}/.local/share/icons/hicolor/scalable/apps/io.github.minimal.Pomodoro.svg"

echo "Uninstalled Minimal Pomodoro."
