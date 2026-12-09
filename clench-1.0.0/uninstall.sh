#!/usr/bin/env bash
set -euo pipefail

# Clench 1.0.0 Uninstaller - Freedesktop / XDG compliant

SYSTEM_UNINSTALL=0
ALL_UNINSTALL=0
AUTO_YES=0

for arg in "$@"; do
    case "$arg" in
        --system) SYSTEM_UNINSTALL=1 ;;
        --all)    ALL_UNINSTALL=1 ;;
        -y|--yes) AUTO_YES=1 ;;
        -h|--help)
            echo "Usage: $0 [--system | --all] [-y|--yes]"
            echo "  --system   Remove system-wide installation (/usr/local)"
            echo "  --all      Remove both user-local and system-wide installations"
            echo "  -y, --yes  Skip confirmation prompt"
            exit 0
            ;;
        *)
            echo "[ERR] Unknown option: $arg" >&2
            exit 1
            ;;
    esac
done

log_info() { printf '\033[1;34m[INFO]\033[0m  %s\n' "$*"; }
log_ok()   { printf '\033[1;32m[OK]\033[0m    %s\n' "$*"; }
log_warn() { printf '\033[1;33m[WARN]\033[0m  %s\n' "$*"; }

remove_icons_in_root() {
    local icons_root="$1"
    [ -d "$icons_root" ] || return 0

    local updated_themes=()
    for icon_f in "$icons_root"/*/*/mimetypes/application-x-clench.svg; do
        if [ -e "$icon_f" ] || [ -L "$icon_f" ]; then
            local mime_dir size_dir theme_dir
            mime_dir="$(dirname "$icon_f")"
            size_dir="$(dirname "$mime_dir")"
            theme_dir="$(dirname "$size_dir")"

            rm -f "$icon_f"
            log_ok "Da xoa icon: $icon_f"

            rmdir "$mime_dir" 2>/dev/null || true
            rmdir "$size_dir" 2>/dev/null || true

            updated_themes+=("$theme_dir")
        fi
    done

    if command -v gtk-update-icon-cache >/dev/null 2>&1 && [ "${#updated_themes[@]}" -gt 0 ]; then
        local t
        for t in $(printf '%s\n' "${updated_themes[@]}" | sort -u); do
            if [ -f "$t/index.theme" ]; then
                gtk-update-icon-cache -f "$t" >/dev/null 2>&1 || true
            fi
        done
        log_ok "Da cap nhat icon cache ($icons_root)."
    fi
}

remove_target() {
    local bin_dir="$1"
    local data_base="$2"
    local label="$3"

    log_info "Dang go cai dat Clench ($label)..."
    for f in \
        "$bin_dir/clench" \
        "$bin_dir/clench-tui" \
        "$data_base/applications/clench-tui.desktop" \
        "$data_base/mime/packages/clench.xml"
    do
        if [ -e "$f" ] || [ -L "$f" ]; then
            rm -f "$f"
            log_ok "Da xoa: $f"
        fi
    done

    if [ -d "$data_base/clench" ]; then
        rm -rf "$data_base/clench"
        log_ok "Da xoa thu muc: $data_base/clench"
    fi

    remove_icons_in_root "$data_base/icons"
    if [ "$label" = "user-local" ]; then
        remove_icons_in_root "$HOME/.icons"
    fi

    if command -v update-mime-database >/dev/null 2>&1 && [ -d "$data_base/mime" ]; then
        update-mime-database "$data_base/mime" >/dev/null 2>&1 || true
        log_ok "Da cap nhat MIME database ($data_base/mime)."
    fi
    if command -v update-desktop-database >/dev/null 2>&1 && [ -d "$data_base/applications" ]; then
        update-desktop-database "$data_base/applications" >/dev/null 2>&1 || true
        log_ok "Da cap nhat Desktop database ($data_base/applications)."
    fi
}

if [ "$AUTO_YES" -eq 0 ] && [ -t 0 ]; then
    read -r -p "Ban co chac chan muon go cai dat Clench khong? [y/N]: " ans
    case "$ans" in
        [yY]|[yY][eE][sS]) ;;
        *) log_info "Da huy go cai dat."; exit 0 ;;
    esac
fi

if [ "$ALL_UNINSTALL" -eq 1 ] || [ "$SYSTEM_UNINSTALL" -eq 0 ]; then
    USER_BIN="${XDG_BIN_HOME:-$HOME/.local/bin}"
    USER_DATA="${XDG_DATA_HOME:-$HOME/.local/share}"
    remove_target "$USER_BIN" "$USER_DATA" "user-local"
fi

if [ "$ALL_UNINSTALL" -eq 1 ] || [ "$SYSTEM_UNINSTALL" -eq 1 ]; then
    if [ "$(id -u)" -ne 0 ]; then
        log_warn "Can quyen root de go ban --system (bo qua hoac chay lai voi sudo)."
    else
        PREFIX="${PREFIX:-/usr/local}"
        remove_target "$PREFIX/bin" "$PREFIX/share" "system-wide"
    fi
fi

if command -v thunar >/dev/null 2>&1; then
    log_info "Neu dang mo Thunar, co the chay 'thunar -q' va mo lai de xoa cache icon cu."
fi

log_ok "=== Da go cai dat Clench 1.0.0 hoan tat! ==="
