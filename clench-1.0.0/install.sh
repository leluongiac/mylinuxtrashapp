#!/usr/bin/env bash
set -euo pipefail

# Clench Installer - Freedesktop / XDG Base Directory compliant
# Supports: Debian/Ubuntu (apt), Fedora/RHEL (dnf), Arch (pacman), openSUSE (zypper), Alpine (apk)

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SYSTEM_INSTALL=0
AUTO_YES=0

for arg in "$@"; do
    case "$arg" in
        --system) SYSTEM_INSTALL=1 ;;
        -y|--yes) AUTO_YES=1 ;;
        -h|--help)
            echo "Usage: $0 [--system] [-y|--yes]"
            echo "  --system   Install system-wide to /usr/local (requires root/sudo)"
            echo "  -y, --yes  Automatically answer yes to dependency prompts"
            exit 0
            ;;
        *)
            echo "[ERR] Unknown option: $arg" >&2
            exit 1
            ;;
    esac
done

log_info()  { printf '\033[1;34m[INFO]\033[0m  %s\n' "$*"; }
log_check() { printf '\033[1;36m[CHECK]\033[0m %s\n' "$*"; }
log_ok()    { printf '\033[1;32m[OK]\033[0m    %s\n' "$*"; }
log_warn()  { printf '\033[1;33m[WARN]\033[0m  %s\n' "$*"; }
log_err()   { printf '\033[1;31m[ERR]\033[0m   %s\n' "$*" >&2; }

detect_pkg_manager() {
    if command -v apt-get >/dev/null 2>&1; then echo "apt"
    elif command -v dnf >/dev/null 2>&1; then echo "dnf"
    elif command -v pacman >/dev/null 2>&1; then echo "pacman"
    elif command -v zypper >/dev/null 2>&1; then echo "zypper"
    elif command -v apk >/dev/null 2>&1; then echo "apk"
    else echo "unknown"
    fi
}

ask_install_pkgs() {
    local pm="$1"
    shift
    local pkgs=("$@")
    if [ "${#pkgs[@]}" -eq 0 ]; then
        return 0
    fi

    log_warn "Thieu cac goi/cong cu can thiet: ${pkgs[*]}"
    local ans="n"
    if [ "$AUTO_YES" -eq 1 ]; then
        ans="y"
    elif [ -t 0 ]; then
        read -r -p "Ban co muon tu dong cai dat (${pkgs[*]}) bang '$pm' khong? [y/N]: " ans
    else
        log_err "Khong co terminal tuong tac de hoi cai dat goi thieu. Hay cai thu cong: ${pkgs[*]}"
        return 1
    fi

    case "$ans" in
        [yY]|[yY][eE][sS])
            local sudo_cmd=""
            if [ "$(id -u)" -ne 0 ]; then
                if command -v sudo >/dev/null 2>&1; then
                    sudo_cmd="sudo"
                else
                    log_err "Khong co quyen root va khong tim thay 'sudo'. Hay cai thu cong: ${pkgs[*]}"
                    return 1
                fi
            fi
            log_info "Dang cai dat: ${pkgs[*]}..."
            case "$pm" in
                apt)    $sudo_cmd apt-get update && $sudo_cmd apt-get install -y "${pkgs[@]}" ;;
                dnf)    $sudo_cmd dnf install -y "${pkgs[@]}" ;;
                pacman) $sudo_cmd pacman -Sy --noconfirm "${pkgs[@]}" ;;
                zypper) $sudo_cmd zypper install -y "${pkgs[@]}" ;;
                apk)    $sudo_cmd apk add "${pkgs[@]}" ;;
                *)      log_err "Khong nhan dien duoc trinh quan ly goi. Hay cai thu cong: ${pkgs[*]}"; return 1 ;;
            esac
            ;;
        *)
            log_err "Da huy cai dat cong cu thieu. Khong the tiep tuc."
            return 1
            ;;
    esac
}

log_info "=== Bat dau cai dat Clench 1.0.0 (CLZ1) ==="

PM="$(detect_pkg_manager)"
log_info "Trinh quan ly goi phat hien: $PM"

# 1. Check required tools: C++17 compiler, python3, tar
CXX_BIN=""
MISSING_PKGS=()

log_check "Kiem tra trinh bien dich C++17 (g++ / clang++)..."
if command -v g++ >/dev/null 2>&1; then
    CXX_BIN="g++"
    log_ok "Tim thay g++: $(g++ --version | head -n1)"
elif command -v clang++ >/dev/null 2>&1; then
    CXX_BIN="clang++"
    log_ok "Tim thay clang++: $(clang++ --version | head -n1)"
else
    log_warn "Khong tim thay g++ hoac clang++."
    case "$PM" in
        apt)    MISSING_PKGS+=("g++") ;;
        dnf)    MISSING_PKGS+=("gcc-c++") ;;
        pacman) MISSING_PKGS+=("gcc") ;;
        zypper) MISSING_PKGS+=("gcc-c++") ;;
        apk)    MISSING_PKGS+=("g++") ;;
        *)      MISSING_PKGS+=("g++") ;;
    esac
fi

log_check "Kiem tra python3 va module curses..."
if command -v python3 >/dev/null 2>&1; then
    log_ok "Tim thay python3: $(python3 --version)"
    if python3 -c "import curses" >/dev/null 2>&1; then
        log_ok "Module python3 'curses' san sang."
    else
        log_warn "python3 thieu module curses."
        case "$PM" in
            apk) MISSING_PKGS+=("python3-tkinter" "ncurses") ;;
            *)   MISSING_PKGS+=("python3") ;;
        esac
    fi
else
    log_warn "Khong tim thay python3."
    MISSING_PKGS+=("python3")
fi

log_check "Kiem tra tar..."
if command -v tar >/dev/null 2>&1; then
    log_ok "Tim thay tar: $(tar --version | head -n1)"
else
    log_warn "Khong tim thay tar."
    MISSING_PKGS+=("tar")
fi

if [ "${#MISSING_PKGS[@]}" -gt 0 ]; then
    ask_install_pkgs "$PM" "${MISSING_PKGS[@]}"
    if [ -z "$CXX_BIN" ]; then
        if command -v g++ >/dev/null 2>&1; then CXX_BIN="g++"
        elif command -v clang++ >/dev/null 2>&1; then CXX_BIN="clang++"
        else log_err "Van khong tim thay trinh bien dich C++."; exit 1
        fi
    fi
fi

# Optional Freedesktop helpers
for opt_tool in update-desktop-database update-mime-database desktop-file-validate; do
    if command -v "$opt_tool" >/dev/null 2>&1; then
        log_ok "Cong cu Freedesktop san sang: $opt_tool"
    else
        log_warn "Khong co '$opt_tool' (tuy chon - van cai dat binh thuong)."
    fi
done

# 2. Resolve XDG / Freedesktop target directories
if [ "$SYSTEM_INSTALL" -eq 1 ]; then
    if [ "$(id -u)" -ne 0 ]; then
        log_err "Cai dat --system can quyen root (chay voi sudo)."
        exit 1
    fi
    PREFIX="${PREFIX:-/usr/local}"
    BIN_DIR="$PREFIX/bin"
    DATA_BASE="$PREFIX/share"
else
    BIN_DIR="${XDG_BIN_HOME:-$HOME/.local/bin}"
    DATA_BASE="${XDG_DATA_HOME:-$HOME/.local/share}"
fi

APP_DATA_DIR="$DATA_BASE/clench"
DESKTOP_DIR="$DATA_BASE/applications"
MIME_PKG_DIR="$DATA_BASE/mime/packages"

log_info "Thu muc cai dat (Freedesktop/XDG):"
log_info "  Binaries : $BIN_DIR"
log_info "  Data/Docs: $APP_DATA_DIR"
log_info "  Desktop  : $DESKTOP_DIR"
log_info "  MIME     : $MIME_PKG_DIR"

mkdir -p "$BIN_DIR" "$APP_DATA_DIR" "$DESKTOP_DIR" "$MIME_PKG_DIR"

# 3. Compile clench.cpp
log_info "Dang bien dich clench.cpp voi $CXX_BIN -O3 -std=c++17..."
"$CXX_BIN" -O3 -std=c++17 -pthread -Wall -Wextra "$SCRIPT_DIR/clench.cpp" -o "$BIN_DIR/clench"
chmod 0755 "$BIN_DIR/clench"
log_ok "Da bien dich va cai dat: $BIN_DIR/clench"

# 4. Install clench_tui.py -> clench-tui
log_info "Dang cai dat clench-tui..."
install -m 0755 "$SCRIPT_DIR/clench_tui.py" "$BIN_DIR/clench-tui"
log_ok "Da cai dat: $BIN_DIR/clench-tui"

# 5. Install data, docs & uninstall script
install -m 0644 "$SCRIPT_DIR/README.md" "$APP_DATA_DIR/README.md"
install -m 0644 "$SCRIPT_DIR/clench.cpp" "$APP_DATA_DIR/clench.cpp"
install -m 0755 "$SCRIPT_DIR/uninstall.sh" "$APP_DATA_DIR/uninstall.sh"
log_ok "Da sao chep tai lieu va uninstall.sh vao $APP_DATA_DIR"

# 6. Freedesktop Desktop Entry (.desktop) - Spec 1.5
log_info "Dang tao Freedesktop Desktop Entry..."
cat > "$DESKTOP_DIR/clench-tui.desktop" << EOF
[Desktop Entry]
Version=1.5
Type=Application
Name=Clench TUI
GenericName=High-Ratio Archiver
Comment=Ultra-high-ratio context-mixing compressor & TUI (.clz)
Exec=$BIN_DIR/clench-tui %F
Icon=utilities-terminal
Terminal=true
Categories=Utility;Archiving;Compression;
MimeType=application/x-clench;
StartupNotify=false
EOF
chmod 0755 "$DESKTOP_DIR/clench-tui.desktop"
log_ok "Da tao: $DESKTOP_DIR/clench-tui.desktop"

if command -v desktop-file-validate >/dev/null 2>&1; then
    if desktop-file-validate "$DESKTOP_DIR/clench-tui.desktop"; then
        log_ok "File .desktop hop le theo chuan Freedesktop."
    else
        log_warn "File .desktop co canh bao khi validate."
    fi
fi

# 7. Freedesktop Shared MIME-info XML & Icon for .clz
log_info "Dang dang ky MIME type cho duoi .clz..."
cat > "$MIME_PKG_DIR/clench.xml" << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="application/x-clench">
    <comment>Clench Compressed Archive</comment>
    <icon name="application-x-clench"/>
    <magic priority="50">
      <match type="string" value="CLZ1" offset="0"/>
    </magic>
    <glob pattern="*.clz"/>
    <glob pattern="*.tar.clz"/>
    <glob pattern="*.tclz"/>
  </mime-type>
</mime-info>
EOF
chmod 0644 "$MIME_PKG_DIR/clench.xml"
log_ok "Da tao: $MIME_PKG_DIR/clench.xml"

log_info "Dang cai dat icon cho dinh dang .clz..."
HICOLOR_DIR="$DATA_BASE/icons/hicolor"
ICON_DIR="$HICOLOR_DIR/scalable/mimetypes"
ICON_FILE="$ICON_DIR/application-x-clench.svg"
mkdir -p "$ICON_DIR"

if [ ! -f "$HICOLOR_DIR/index.theme" ] && [ -f "/usr/share/icons/hicolor/index.theme" ]; then
    cp "/usr/share/icons/hicolor/index.theme" "$HICOLOR_DIR/index.theme" 2>/dev/null || true
fi

cat > "$ICON_FILE" << 'EOF'
<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64" viewBox="0 0 64 64">
  <rect x="10" y="5" width="44" height="56" rx="3.5" ry="3.5" fill="#000000" opacity="0.2"/>
  <rect x="10" y="4" width="44" height="56" rx="3.5" ry="3.5" fill="#d67a96"/>
  <path d="M 13.5,4 C 11.56,4 10,5.56 10,7.5 V 8.5 C 10,6.56 11.56,5 13.5,5 H 50.5 C 52.44,5 54,6.56 54,8.5 V 7.5 C 54,5.56 52.44,4 50.5,4 Z" fill="#ffffff" opacity="0.25"/>
  <rect x="29" y="4" width="6" height="25" fill="#000000" opacity="0.18"/>
  <g fill="#ffffff" opacity="0.92">
    <rect x="29" y="5"  width="3" height="2"/>
    <rect x="32" y="7"  width="3" height="2"/>
    <rect x="29" y="9"  width="3" height="2"/>
    <rect x="32" y="11" width="3" height="2"/>
    <rect x="29" y="13" width="3" height="2"/>
    <rect x="32" y="15" width="3" height="2"/>
    <rect x="29" y="17" width="3" height="2"/>
    <rect x="32" y="19" width="3" height="2"/>
    <rect x="29" y="21" width="3" height="2"/>
    <rect x="32" y="23" width="3" height="2"/>
    <rect x="29" y="25" width="3" height="2"/>
    <rect x="32" y="27" width="3" height="2"/>
  </g>
  <path d="M 29.2,28 H 34.8 C 35.46,28 36,28.54 36,29.2 V 31.8 C 36,32.46 35.46,33 34.8,33 H 29.2 C 28.54,33 28,32.46 28,31.8 V 29.2 C 28,28.54 28.54,28 29.2,28 Z M 29,32 H 35 V 37.5 C 35,38.33 34.33,39 33.5,39 H 30.5 C 29.67,39 29,38.33 29,37.5 Z M 30.5,34.5 V 37 H 33.5 V 34.5 Z" fill="#000000" fill-rule="evenodd" opacity="0.16"/>
  <path d="M 29.2,27 H 34.8 C 35.46,27 36,27.54 36,28.2 V 30.8 C 36,31.46 35.46,32 34.8,32 H 29.2 C 28.54,32 28,31.46 28,30.8 V 28.2 C 28,27.54 28.54,27 29.2,27 Z M 29,31 H 35 V 36.5 C 35,37.33 34.33,38 33.5,38 H 30.5 C 29.67,38 29,37.33 29,36.5 Z M 30.5,33.5 V 36 H 33.5 V 33.5 Z" fill="#f8f8f8" fill-rule="evenodd"/>
  <g fill="none" stroke="#000000" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round" opacity="0.16" transform="translate(0,1)">
    <path d="M 26,45.4 C 25.3,44.8 24.4,44.5 23.3,44.5 C 21.3,44.5 20,46.1 20,48.5 C 20,50.9 21.3,52.5 23.3,52.5 C 24.4,52.5 25.3,52.2 26,51.6"/>
    <path d="M 29.5,44.5 V 52.5 H 34.8"/>
    <path d="M 38,44.5 H 44 L 38,52.5 H 44"/>
  </g>
  <g fill="none" stroke="#ffffff" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round">
    <path d="M 26,45.4 C 25.3,44.8 24.4,44.5 23.3,44.5 C 21.3,44.5 20,46.1 20,48.5 C 20,50.9 21.3,52.5 23.3,52.5 C 24.4,52.5 25.3,52.2 26,51.6"/>
    <path d="M 29.5,44.5 V 52.5 H 34.8"/>
    <path d="M 38,44.5 H 44 L 38,52.5 H 44"/>
  </g>
</svg>
EOF
chmod 0644 "$ICON_FILE"
log_ok "Da tao icon mac dinh: $ICON_FILE"

# Cai them vao theme GTK hien tai (cho user) de khong bi icon mac dinh cua theme de len
if [ "$SYSTEM_INSTALL" -eq 0 ]; then
    ACTIVE_THEME=""
    if command -v gsettings >/dev/null 2>&1; then
        ACTIVE_THEME="$(gsettings get org.gnome.desktop.interface icon-theme 2>/dev/null | tr -d "'\"")" || true
    fi
    if [ -z "$ACTIVE_THEME" ] && [ -f "${XDG_CONFIG_HOME:-$HOME/.config}/gtk-3.0/settings.ini" ]; then
        ACTIVE_THEME="$(sed -n 's/^gtk-icon-theme-name=//p' "${XDG_CONFIG_HOME:-$HOME/.config}/gtk-3.0/settings.ini" | head -n1 | tr -d "'\" \r")" || true
    fi

    if [ -n "$ACTIVE_THEME" ] && [ "$ACTIVE_THEME" != "hicolor" ]; then
        USER_THEME_DIR=""
        SYS_INDEX=""
        if [ -d "$HOME/.icons/$ACTIVE_THEME" ]; then
            USER_THEME_DIR="$HOME/.icons/$ACTIVE_THEME"
        elif [ -d "$DATA_BASE/icons/$ACTIVE_THEME" ]; then
            USER_THEME_DIR="$DATA_BASE/icons/$ACTIVE_THEME"
        elif [ -f "/usr/share/icons/$ACTIVE_THEME/index.theme" ]; then
            USER_THEME_DIR="$DATA_BASE/icons/$ACTIVE_THEME"
            SYS_INDEX="/usr/share/icons/$ACTIVE_THEME/index.theme"
        fi

        if [ -n "$USER_THEME_DIR" ]; then
            mkdir -p "$USER_THEME_DIR"
            if [ -n "$SYS_INDEX" ] && [ ! -f "$USER_THEME_DIR/index.theme" ]; then
                cp "$SYS_INDEX" "$USER_THEME_DIR/index.theme" 2>/dev/null || true
            fi

            TARGET_SUBDIR="scalable/mimetypes"
            if [ -f "$USER_THEME_DIR/index.theme" ] && ! grep -q "scalable/mimetypes" "$USER_THEME_DIR/index.theme"; then
                if grep -q "64x64/mimetypes" "$USER_THEME_DIR/index.theme"; then
                    TARGET_SUBDIR="64x64/mimetypes"
                elif grep -q "48x48/mimetypes" "$USER_THEME_DIR/index.theme"; then
                    TARGET_SUBDIR="48x48/mimetypes"
                fi
            fi

            mkdir -p "$USER_THEME_DIR/$TARGET_SUBDIR"
            install -m 0644 "$ICON_FILE" "$USER_THEME_DIR/$TARGET_SUBDIR/application-x-clench.svg"
            if command -v gtk-update-icon-cache >/dev/null 2>&1; then
                gtk-update-icon-cache -f "$USER_THEME_DIR" >/dev/null 2>&1 || true
            fi
            log_ok "Da cai icon cho theme hien tai ($ACTIVE_THEME): $USER_THEME_DIR/$TARGET_SUBDIR/application-x-clench.svg"
        fi
    fi
fi

if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -f "$HICOLOR_DIR" >/dev/null 2>&1 || true
    log_ok "Da cap nhat icon cache."
fi
if command -v update-mime-database >/dev/null 2>&1; then
    update-mime-database "$DATA_BASE/mime" >/dev/null 2>&1 || true
    log_ok "Da cap nhat MIME database."
fi
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$DESKTOP_DIR" >/dev/null 2>&1 || true
    log_ok "Da cap nhat Desktop database."
fi

# 8. PATH verification
case ":$PATH:" in
    *":$BIN_DIR:"*)
        log_ok "$BIN_DIR da co trong PATH."
        ;;
    *)
        log_warn "$BIN_DIR chua co trong PATH hien tai!"
        log_warn "Hay them dong sau vao ~/.bashrc hoac ~/.zshrc:"
        echo "    export PATH=\"$BIN_DIR:\$PATH\""
        ;;
esac

log_ok "=== Cai dat Clench 1.0.0 hoan tat! Chay 'clench-tui' hoac 'clench --help' de bat dau. ==="
