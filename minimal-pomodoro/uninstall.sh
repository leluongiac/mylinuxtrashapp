#!/usr/bin/env bash
set -euo pipefail

PROG_NAME="${0##*/}"
APP_ID="io.github.minimal.Pomodoro"
APP_NAME="minimal-pomodoro"

PURGE=0
ALLOW_ROOT=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --purge)
            PURGE=1
            shift
            ;;
        --allow-root)
            ALLOW_ROOT=1
            shift
            ;;
        -h|--help)
            cat <<EOF
Usage: ./${PROG_NAME} [OPTION]...
Uninstall Minimal Pomodoro from the current user's XDG directories.

Options:
      --purge       also remove user configuration, cache, and state data
      --allow-root  allow running as root (not recommended)
  -h, --help        display this help and exit
EOF
            exit 0
            ;;
        *)
            printf "%s: unrecognized option '%s'\n" "${PROG_NAME}" "$1" >&2
            printf "Try './%s --help' for more information.\n" "${PROG_NAME}" >&2
            exit 1
            ;;
    esac
done

# Hỗ trợ màu sắc theo phong cách Arch/GNU khi xuất ra terminal, tự tắt nếu pipe hoặc bật NO_COLOR
if [[ -t 1 && -z "${NO_COLOR:-}" ]]; then
    C_RESET=$'\033[0m'
    C_BOLD=$'\033[1m'
    C_GREEN=$'\033[1;32m'
    C_BLUE=$'\033[1;34m'
    C_YELLOW=$'\033[1;33m'
    C_RED=$'\033[1;31m'
else
    C_RESET="" C_BOLD="" C_GREEN="" C_BLUE="" C_YELLOW="" C_RED=""
fi

log_step() { printf "%s==>%s %s[%s] %s%s\n" "${C_GREEN}" "${C_RESET}" "${C_BOLD}" "$1" "$2" "${C_RESET}"; }
log_info() { printf "  %s->%s %s\n" "${C_BLUE}" "${C_RESET}" "$1"; }
log_ok()   { printf "  %s->%s %s\n" "${C_BLUE}" "${C_RESET}" "$1"; }
log_skip() { printf "  %s->%s Skipping (not found): %s\n" "${C_BLUE}" "${C_RESET}" "$1"; }
log_warn() { printf "%s%s: warning:%s %s\n" "${C_YELLOW}" "${PROG_NAME}" "${C_RESET}" "$1" >&2; }
log_err()  { printf "%s%s: error:%s %s\n" "${C_RED}" "${PROG_NAME}" "${C_RESET}" "$1" >&2; }

if [[ "${EUID}" -eq 0 && "${ALLOW_ROOT}" -eq 0 ]]; then
    log_err "refusing to run as root; this script removes files from the current user's ~/.local directory"
    log_err "run without sudo: ./${PROG_NAME} (or pass --allow-root to override)"
    exit 1
fi

XDG_DATA_HOME="${XDG_DATA_HOME:-${HOME}/.local/share}"
XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-${HOME}/.config}"
XDG_CACHE_HOME="${XDG_CACHE_HOME:-${HOME}/.cache}"
XDG_STATE_HOME="${XDG_STATE_HOME:-${HOME}/.local/state}"
BIN_DIR="${XDG_BIN_HOME:-${HOME}/.local/bin}"

APP_SHARE="${XDG_DATA_HOME}/minimal-pomodoro"
APPS_DIR="${XDG_DATA_HOME}/applications"
HICOLOR_DIR="${XDG_DATA_HOME}/icons/hicolor"

EXEC_PATH="${BIN_DIR}/${APP_NAME}"
DESKTOP_PATH="${APPS_DIR}/${APP_ID}.desktop"
ICON_PATH="${HICOLOR_DIR}/scalable/apps/${APP_ID}.svg"

remove_path() {
    local target="$1"
    local label="$2"
    if [[ -e "${target}" || -L "${target}" ]]; then
        rm -rf "${target}"
        log_ok "Removed ${label}: ${target}"
    else
        log_skip "${target}"
    fi
}

# Bước 1: Xoá mã nguồn ứng dụng
log_step "1/6" "Removing application package directory..."
remove_path "${APP_SHARE}" "application directory"

# Bước 2: Xoá tệp thực thi
log_step "2/6" "Removing executable wrapper from ${BIN_DIR}..."
remove_path "${EXEC_PATH}" "executable wrapper"

# Bước 3: Xoá Desktop Entry
log_step "3/6" "Removing desktop entry..."
remove_path "${DESKTOP_PATH}" "desktop entry"

# Bước 4: Xoá biểu tượng
log_step "4/6" "Removing application icon..."
remove_path "${ICON_PATH}" "SVG icon"

# Bước 5: Làm mới Desktop Database & Icon Cache
log_step "5/6" "Refreshing desktop and icon caches..."
if [[ -d "${APPS_DIR}" ]] && command -v update-desktop-database >/dev/null 2>&1; then
    if update-desktop-database "${APPS_DIR}" >/dev/null 2>&1; then
        log_ok "Updated desktop database: ${APPS_DIR}"
    else
        log_warn "update-desktop-database exited with non-zero status (non-fatal)"
    fi
else
    log_info "Skipping update-desktop-database"
fi

if [[ -d "${HICOLOR_DIR}" ]]; then
    cache_refreshed=0
    for cache_tool in gtk4-update-icon-cache gtk-update-icon-cache; do
        if command -v "${cache_tool}" >/dev/null 2>&1; then
            if "${cache_tool}" -f -t "${HICOLOR_DIR}" >/dev/null 2>&1; then
                log_ok "Updated icon cache with ${cache_tool}: ${HICOLOR_DIR}"
            else
                log_warn "${cache_tool} exited with non-zero status (non-fatal)"
            fi
            cache_refreshed=1
        fi
    done
    if [[ "${cache_refreshed}" -eq 0 ]] && command -v update-icon-caches >/dev/null 2>&1; then
        update-icon-caches "${HICOLOR_DIR}" >/dev/null 2>&1 || true
        log_ok "Updated icon cache with update-icon-caches: ${HICOLOR_DIR}"
    fi
else
    log_info "Skipping icon cache refresh (${HICOLOR_DIR} not present)"
fi

# Bước 6: Kiểm tra dữ liệu cấu hình / cache của người dùng
log_step "6/6" "Checking user configuration, cache, and state directories..."
USER_DIRS=(
    "${XDG_CONFIG_HOME}/minimal-pomodoro"
    "${XDG_CACHE_HOME}/minimal-pomodoro"
    "${XDG_STATE_HOME}/minimal-pomodoro"
)

if [[ "${PURGE}" -eq 1 ]]; then
    for d in "${USER_DIRS[@]}"; do
        remove_path "${d}" "user data directory"
    done
else
    preserved_any=0
    for d in "${USER_DIRS[@]}"; do
        if [[ -e "${d}" || -L "${d}" ]]; then
            log_info "Preserving user data: ${d}"
            preserved_any=1
        fi
    done
    if [[ "${preserved_any}" -eq 1 ]]; then
        log_info "Run './${PROG_NAME} --purge' to remove user data directories as well."
    else
        log_info "No user configuration, cache, or state directories found."
    fi
fi

echo ""
printf "%s==>%s %sUninstallation complete.%s\n" "${C_GREEN}" "${C_RESET}" "${C_BOLD}" "${C_RESET}"