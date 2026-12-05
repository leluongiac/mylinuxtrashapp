#!/usr/bin/env bash
set -euo pipefail

PROG_NAME="${0##*/}"
APP_ID="io.github.minimal.Pomodoro"
APP_NAME="minimal-pomodoro"
PKG_NAME="minimal_pomodoro"

SKIP_DEPS_CHECK=0
ALLOW_ROOT=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --skip-deps-check)
            SKIP_DEPS_CHECK=1
            shift
            ;;
        --allow-root)
            ALLOW_ROOT=1
            shift
            ;;
        -h|--help)
            cat <<EOF
Usage: ./${PROG_NAME} [OPTION]...
Install Minimal Pomodoro for the current user following the XDG Base Directory Specification.

Options:
      --skip-deps-check   skip Python, GTK 4, and Libadwaita dependency checks
      --allow-root        allow running as root (not recommended)
  -h, --help              display this help and exit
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
log_warn() { printf "%s%s: warning:%s %s\n" "${C_YELLOW}" "${PROG_NAME}" "${C_RESET}" "$1" >&2; }
log_err()  { printf "%s%s: error:%s %s\n" "${C_RED}" "${PROG_NAME}" "${C_RESET}" "$1" >&2; }

if [[ "${EUID}" -eq 0 && "${ALLOW_ROOT}" -eq 0 ]]; then
    log_err "refusing to run as root; this script installs into the current user's ~/.local directory"
    log_err "run without sudo: ./${PROG_NAME} (or pass --allow-root to override)"
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

XDG_DATA_HOME="${XDG_DATA_HOME:-${HOME}/.local/share}"
BIN_DIR="${XDG_BIN_HOME:-${HOME}/.local/bin}"
APP_SHARE="${XDG_DATA_HOME}/minimal-pomodoro"
APPS_DIR="${XDG_DATA_HOME}/applications"
HICOLOR_DIR="${XDG_DATA_HOME}/icons/hicolor"
ICON_DIR="${HICOLOR_DIR}/scalable/apps"

SRC_PKG="${SCRIPT_DIR}/src/${PKG_NAME}"
SRC_DESKTOP="${SCRIPT_DIR}/data/${APP_ID}.desktop"
SRC_ICON="${SCRIPT_DIR}/data/${APP_ID}.svg"

EXEC_PATH="${BIN_DIR}/${APP_NAME}"
DEST_DESKTOP="${APPS_DIR}/${APP_ID}.desktop"
DEST_ICON="${ICON_DIR}/${APP_ID}.svg"

# Kiểm tra 1 binary python3 có đủ >= 3.10 + cairo + gi + Gtk 4.0 + Adw 1 không
probe_python_deps() {
    local py_bin="$1"
    "${py_bin}" - <<'PY' 2>&1
import sys

if sys.version_info < (3, 10):
    raise SystemExit(f"Python {sys.version.split()[0]} (>= 3.10 required)")

missing = []
try:
    import cairo  # noqa: F401
except Exception as e:
    missing.append(f"cairo ({e})")

try:
    import gi
except Exception as e:
    missing.append(f"gi/PyGObject ({e})")
    raise SystemExit("missing " + "; ".join(missing))

for ns, ver in (("Gtk", "4.0"), ("Adw", "1")):
    try:
        gi.require_version(ns, ver)
    except Exception as e:
        missing.append(f"{ns} {ver} ({e})")

if missing:
    raise SystemExit("missing " + "; ".join(missing))

try:
    from gi.repository import Gtk, Adw, Gio, GLib  # noqa: F401
except Exception as e:
    raise SystemExit(f"failed to load Gtk/Adw GI typelibs: {e}")
PY
}

print_distro_install_hint() {
    local distro_id="" distro_like=""
    if [[ -r /etc/os-release ]]; then
        # shellcheck disable=SC1091
        distro_id="$(. /etc/os-release && printf '%s' "${ID:-}")"
        distro_like="$(. /etc/os-release && printf '%s' "${ID_LIKE:-}")"
    fi

    echo "" >&2
    printf "Install the required system packages for your distribution:\n" >&2
    case " ${distro_id} ${distro_like} " in
        *" ubuntu "*|*" debian "*|*" linuxmint "*|*" pop "*)
            printf "  sudo apt update && sudo apt install python3 python3-gi python3-gi-cairo gir1.2-gtk-4.0 gir1.2-adw-1\n" >&2
            ;;
        *" fedora "*|*" rhel "*|*" centos "*|*" rocky "*|*" alma "*|*" nobara "*)
            printf "  sudo dnf install python3 python3-gobject gtk4 libadwaita\n" >&2
            ;;
        *" arch "*|*" manjaro "*|*" endeavouros "*|*" cachyos "*|*" garuda "*)
            printf "  sudo pacman -S --needed python python-gobject gtk4 libadwaita\n" >&2
            ;;
        *" opensuse "*|*" suse "*)
            printf "  sudo zypper install python3 python3-gobject python3-gobject-cairo python3-gobject-Gdk typelib-1_0-Gtk-4_0 typelib-1_0-Adw-1\n" >&2
            ;;
        *" void "*)
            printf "  sudo xbps-install -S python3 python3-gobject gtk4 libadwaita\n" >&2
            ;;
        *" alpine "*|*" postmarketos "*)
            printf "  sudo apk add python3 py3-gobject3 gtk4.0 libadwaita\n" >&2
            ;;
        *" solus "*)
            printf "  sudo eopkg install python3 python-gobject libgtk-4 libadwaita\n" >&2
            ;;
        *" gentoo "*)
            printf "  sudo emerge dev-python/pygobject gui-libs/gtk:4 gui-libs/libadwaita\n" >&2
            ;;
        *" nixos "*)
            printf "  NixOS: add python3, python3Packages.pygobject3, python3Packages.pycairo, gtk4, and libadwaita to your Nix environment.\n" >&2
            ;;
        *)
            printf "  - Ubuntu/Debian : sudo apt install python3 python3-gi python3-gi-cairo gir1.2-gtk-4.0 gir1.2-adw-1\n" >&2
            printf "  - Fedora        : sudo dnf install python3 python3-gobject gtk4 libadwaita\n" >&2
            printf "  - Arch Linux    : sudo pacman -S --needed python python-gobject gtk4 libadwaita\n" >&2
            printf "  - openSUSE      : sudo zypper install python3 python3-gobject python3-gobject-cairo python3-gobject-Gdk typelib-1_0-Gtk-4_0 typelib-1_0-Adw-1\n" >&2
            printf "  - Void Linux    : sudo xbps-install -S python3 python3-gobject gtk4 libadwaita\n" >&2
            printf "  - Alpine Linux  : sudo apk add python3 py3-gobject3 gtk4.0 libadwaita\n" >&2
            ;;
    esac
}

# ------------------------------------------------------------------
# Bước 1: Kiểm tra tệp nguồn
# ------------------------------------------------------------------
log_step "1/7" "Checking source files in ${SCRIPT_DIR}..."
for required_path in "${SRC_PKG}" "${SRC_DESKTOP}" "${SRC_ICON}"; do
    if [[ ! -e "${required_path}" ]]; then
        log_err "missing required source path: ${required_path}"
        exit 1
    fi
    log_ok "Found ${required_path}"
done

# ------------------------------------------------------------------
# Bước 2: Tìm Python phù hợp nhất & kiểm tra dependencies
# Ưu tiên /usr/bin/python3 (tránh dính venv/pyenv/conda tạm thời),
# sau đó mới fallback về python3 trong PATH (NixOS, Homebrew, custom).
# ------------------------------------------------------------------
log_step "2/7" "Selecting Python interpreter and verifying dependencies..."

CANDIDATES=()
add_candidate() {
    local p="$1"
    [[ -n "${p}" && -x "${p}" ]] || return 0
    if [[ "${#CANDIDATES[@]}" -gt 0 ]]; then
        local existing
        for existing in "${CANDIDATES[@]}"; do
            [[ "${existing}" == "${p}" ]] && return 0
        done
    fi
    CANDIDATES+=("${p}")
}

add_candidate "/usr/bin/python3"
if PATH_PY="$(command -v python3 2>/dev/null)"; then
    add_candidate "${PATH_PY}"
fi
add_candidate "/usr/local/bin/python3"
add_candidate "/run/current-system/sw/bin/python3"

if [[ "${#CANDIDATES[@]}" -eq 0 ]]; then
    log_err "no python3 executable found in system paths or PATH"
    print_distro_install_hint
    exit 1
fi

PYTHON_BIN=""
LAST_PROBE_ERR=""

if [[ "${SKIP_DEPS_CHECK}" -eq 1 ]]; then
    PYTHON_BIN="${CANDIDATES[0]}"
    log_warn "dependency check skipped (--skip-deps-check); using ${PYTHON_BIN}"
else
    for py in "${CANDIDATES[@]}"; do
        log_info "Probing ${py}..."
        if probe_out="$(probe_python_deps "${py}")"; then
            PYTHON_BIN="${py}"
            py_ver="$("${py}" -c 'import sys; print(sys.version.split()[0])')"
            log_ok "Selected ${PYTHON_BIN} (Python ${py_ver}; cairo, gi, Gtk 4.0, Adw 1 available)"
            break
        else
            LAST_PROBE_ERR="${probe_out}"
            log_warn "skipping ${py}: ${probe_out}"
        fi
    done

    if [[ -z "${PYTHON_BIN}" ]]; then
        log_err "no suitable Python interpreter found (requires Python >= 3.10, PyGObject, PyCairo, GTK 4.0, Libadwaita 1)"
        if [[ -n "${LAST_PROBE_ERR}" ]]; then
            log_err "last probe failure: ${LAST_PROBE_ERR}"
        fi
        print_distro_install_hint
        exit 1
    fi
fi

# ------------------------------------------------------------------
# Bước 3: Tạo thư mục đích theo chuẩn XDG
# ------------------------------------------------------------------
log_step "3/7" "Creating XDG installation directories..."
for dir in "${APP_SHARE}" "${BIN_DIR}" "${APPS_DIR}" "${ICON_DIR}"; do
    mkdir -p "${dir}"
    log_ok "Prepared ${dir}"
done

# ------------------------------------------------------------------
# Bước 4: Sao chép mã nguồn & biên dịch bytecode
# ------------------------------------------------------------------
log_step "4/7" "Installing application package to ${APP_SHARE}..."
if [[ -d "${APP_SHARE}/${PKG_NAME}" ]]; then
    log_info "Removing previous installation: ${APP_SHARE}/${PKG_NAME}"
    rm -rf "${APP_SHARE}/${PKG_NAME}"
fi
cp -R "${SRC_PKG}" "${APP_SHARE}/"
find "${APP_SHARE}/${PKG_NAME}" -type d -name "__pycache__" -exec rm -rf {} + 2>/dev/null || true
log_ok "Installed package ${PKG_NAME} -> ${APP_SHARE}/${PKG_NAME}"

log_info "Compiling Python bytecode (.pyc)..."
if "${PYTHON_BIN}" -m compileall -q "${APP_SHARE}/${PKG_NAME}" 2>/dev/null; then
    log_ok "Compiled Python bytecode"
else
    log_warn "failed to compile bytecode (continuing anyway)"
fi

# ------------------------------------------------------------------
# Bước 5: Tạo wrapper thực thi tại ~/.local/bin/minimal-pomodoro
# ------------------------------------------------------------------
log_step "5/7" "Creating launcher wrapper at ${EXEC_PATH}..."
APP_SHARE_QUOTED="$(printf '%q' "${APP_SHARE}")"
PYTHON_BIN_QUOTED="$(printf '%q' "${PYTHON_BIN}")"

cat > "${EXEC_PATH}" <<EOF
#!/usr/bin/env bash
set -euo pipefail

APP_DIR=${APP_SHARE_QUOTED}
PYTHON_BIN=${PYTHON_BIN_QUOTED}

export PYTHONPATH="\${APP_DIR}\${PYTHONPATH:+:\${PYTHONPATH}}"
exec "\${PYTHON_BIN}" -m ${PKG_NAME} "\$@"
EOF
chmod 0755 "${EXEC_PATH}"
log_ok "Created executable wrapper (0755): ${EXEC_PATH}"

# ------------------------------------------------------------------
# Bước 6: Cài đặt .desktop (sửa Exec= sang đường dẫn tuyệt đối) & icon
# ------------------------------------------------------------------
log_step "6/7" "Installing desktop entry and application icon..."
cp "${SRC_DESKTOP}" "${DEST_DESKTOP}"

"${PYTHON_BIN}" - "${DEST_DESKTOP}" "${EXEC_PATH}" <<'PY'
import re
import shlex
import sys
from pathlib import Path

desktop_path = Path(sys.argv[1])
exec_path = sys.argv[2]

def format_exec_token(path: str) -> str:
    # Theo Freedesktop Desktop Entry Spec:
    # Nếu có ký tự đặc biệt, bọc "..." và escape \, ", `, $;
    # đồng thời escape \ lần nữa cho quy tắc chuỗi chung (.desktop string).
    reserved = set(' \t\n"\'\\><~|&;$*?#()`')
    if any(ch in reserved for ch in path):
        quoted = (
            path.replace("\\", "\\\\")
                .replace('"', '\\"')
                .replace("`", "\\`")
                .replace("$", "\\$")
        )
        encoded = quoted.replace("\\", "\\\\")
        return f'"{encoded}"'
    return path

def format_string_path(path: str) -> str:
    return path.replace("\\", "\\\\").replace(" ", "\\s")

lines = desktop_path.read_text(encoding="utf-8").splitlines(keepends=True)
new_lines = []
found_exec = False

for line in lines:
    if re.match(r"^\s*Exec\s*=", line):
        found_exec = True
        _, rhs = line.split("=", 1)
        rhs_stripped = rhs.strip()
        try:
            parts = shlex.split(rhs_stripped)
        except ValueError:
            parts = rhs_stripped.split()
        args = parts[1:] if len(parts) > 1 else []
        new_cmd = " ".join([format_exec_token(exec_path), *args])
        ending = "\n" if line.endswith("\n") else ""
        new_lines.append(f"Exec={new_cmd}{ending}")
    elif re.match(r"^\s*TryExec\s*=", line):
        ending = "\n" if line.endswith("\n") else ""
        new_lines.append(f"TryExec={format_string_path(exec_path)}{ending}")
    else:
        new_lines.append(line)

if not found_exec:
    if new_lines and not new_lines[-1].endswith("\n"):
        new_lines[-1] += "\n"
    new_lines.append(f"Exec={format_exec_token(exec_path)}\n")

desktop_path.write_text("".join(new_lines), encoding="utf-8")
PY

chmod 0644 "${DEST_DESKTOP}"
log_ok "Installed desktop entry (absolute Exec=) -> ${DEST_DESKTOP}"
log_info "Desktop Exec line: $(grep -E '^Exec=' "${DEST_DESKTOP}" | head -n1)"

if command -v desktop-file-validate >/dev/null 2>&1; then
    if validate_out="$(desktop-file-validate "${DEST_DESKTOP}" 2>&1)"; then
        log_ok "desktop-file-validate passed"
    else
        log_warn "desktop-file-validate reported issues: ${validate_out}"
    fi
fi

cp "${SRC_ICON}" "${DEST_ICON}"
chmod 0644 "${DEST_ICON}"
log_ok "Installed SVG icon -> ${DEST_ICON}"

# Đảm bảo hicolor có index.theme để GTK4/desktop environment nhận diện icon cục bộ
if [[ ! -e "${HICOLOR_DIR}/index.theme" ]]; then
    for sys_hicolor in /usr/share/icons/hicolor/index.theme /usr/local/share/icons/hicolor/index.theme; do
        if [[ -r "${sys_hicolor}" ]]; then
            cp "${sys_hicolor}" "${HICOLOR_DIR}/index.theme"
            chmod 0644 "${HICOLOR_DIR}/index.theme"
            log_ok "Copied ${sys_hicolor} -> ${HICOLOR_DIR}/index.theme"
            break
        fi
    done
fi

# ------------------------------------------------------------------
# Bước 7: Cập nhật Desktop Database & Icon Cache
# ------------------------------------------------------------------
log_step "7/7" "Updating desktop and icon caches..."

if command -v update-desktop-database >/dev/null 2>&1; then
    if update-desktop-database "${APPS_DIR}" >/dev/null 2>&1; then
        log_ok "Updated desktop database: ${APPS_DIR}"
    else
        log_warn "update-desktop-database exited with non-zero status (non-fatal)"
    fi
else
    log_info "Skipping update-desktop-database (command not found)"
fi

icon_cache_updated=0
for cache_tool in gtk4-update-icon-cache gtk-update-icon-cache; do
    if command -v "${cache_tool}" >/dev/null 2>&1; then
        if "${cache_tool}" -f -t "${HICOLOR_DIR}" >/dev/null 2>&1; then
            log_ok "Updated icon cache with ${cache_tool}: ${HICOLOR_DIR}"
        else
            log_warn "${cache_tool} exited with non-zero status (non-fatal)"
        fi
        icon_cache_updated=1
    fi
done

if [[ "${icon_cache_updated}" -eq 0 ]] && command -v update-icon-caches >/dev/null 2>&1; then
    if update-icon-caches "${HICOLOR_DIR}" >/dev/null 2>&1; then
        log_ok "Updated icon cache with update-icon-caches: ${HICOLOR_DIR}"
    else
        log_warn "update-icon-caches exited with non-zero status (non-fatal)"
    fi
    icon_cache_updated=1
fi

if [[ "${icon_cache_updated}" -eq 0 ]]; then
    log_info "Skipping icon cache update (no cache updater found)"
fi

echo ""
printf "%s==>%s %sInstallation complete!%s\n" "${C_GREEN}" "${C_RESET}" "${C_BOLD}" "${C_RESET}"
log_info "Executable    : ${EXEC_PATH}"
log_info "Python        : ${PYTHON_BIN}"
log_info "Desktop entry : ${DEST_DESKTOP}"
log_info "Icon          : ${DEST_ICON}"

case ":${PATH}:" in
    *":${BIN_DIR}:"*)
        log_ok "PATH check    : ${BIN_DIR} is in PATH (run '${APP_NAME}' from any terminal)"
        ;;
    *)
        echo ""
        log_warn "${BIN_DIR} is not in PATH"
        log_info "GUI app launchers still work because Exec= uses an absolute path."
        log_info "To run '${APP_NAME}' from a terminal, add this to your shell profile (~/.bashrc, ~/.zshrc, etc.):"
        printf "       export PATH=\"%s:\$PATH\"\n" "${BIN_DIR}"
        ;;
esac