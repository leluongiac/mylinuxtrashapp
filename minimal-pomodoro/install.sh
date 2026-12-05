#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP_SHARE="${HOME}/.local/share/minimal-pomodoro"
BIN_DIR="${HOME}/.local/bin"
APPS_DIR="${HOME}/.local/share/applications"
ICON_DIR="${HOME}/.local/share/icons/hicolor/scalable/apps"

mkdir -p "${APP_SHARE}" "${BIN_DIR}" "${APPS_DIR}" "${ICON_DIR}"

rm -rf "${APP_SHARE}/minimal_pomodoro"
cp -r "${SCRIPT_DIR}/src/minimal_pomodoro" "${APP_SHARE}/"

cat > "${BIN_DIR}/minimal-pomodoro" <<'EOF'
#!/usr/bin/env bash
export PYTHONPATH="${HOME}/.local/share/minimal-pomodoro${PYTHONPATH:+:${PYTHONPATH}}"
exec python3 -m minimal_pomodoro "$@"
EOF
chmod +x "${BIN_DIR}/minimal-pomodoro"

cp "${SCRIPT_DIR}/data/io.github.minimal.Pomodoro.desktop" "${APPS_DIR}/"
cp "${SCRIPT_DIR}/data/io.github.minimal.Pomodoro.svg" "${ICON_DIR}/"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "${APPS_DIR}" >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -f -t "${HOME}/.local/share/icons/hicolor" >/dev/null 2>&1 || true
fi

echo "Installed Minimal Pomodoro to ${BIN_DIR}/minimal-pomodoro"
