#!/bin/sh
# Trình cài đặt andress — Kịch bản POSIX shell tương thích mọi bản phân phối Linux
set -eu

# Màu Cyberpunk ANSI (tự tắt khi NO_COLOR hoặc không phải TTY)
if [ -z "${NO_COLOR:-}" ] && [ -t 1 ]; then
    C_CYAN="$(printf '\033[1;36m')"
    C_PURPLE="$(printf '\033[1;35m')"
    C_GREEN="$(printf '\033[1;32m')"
    C_AMBER="$(printf '\033[1;33m')"
    C_RESET="$(printf '\033[0m')"
else
    C_CYAN=""; C_PURPLE=""; C_GREEN=""; C_AMBER=""; C_RESET=""
fi
if [ -z "${NO_COLOR:-}" ] && [ -t 2 ]; then
    E_PINK="$(printf '\033[1;35m')"
    E_CYAN="$(printf '\033[1;36m')"
    E_AMBER="$(printf '\033[1;33m')"
    E_RESET="$(printf '\033[0m')"
else
    E_PINK=""; E_CYAN=""; E_AMBER=""; E_RESET=""
fi

APP_NAME="andress"
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
SRC_PY="${SCRIPT_DIR}/andress.py"

PREFIX=""
USER_MODE=0
NO_COMPILE=0

usage() {
    cat <<EOF
Cách dùng: $0 [TÙY_CHỌN]

Tùy chọn:
  --prefix <DIR>   Cài đặt vào thư mục gốc tùy chỉnh (mặc định: /usr/local nếu là root, ~/.local nếu thường)
  --user           Cài đặt cho người dùng hiện tại vào ~/.local (không cần quyền root)
  --no-compile     Bỏ qua bước biên dịch trước động cơ C11 andress-engine
  -h, --help       Hiển thị hướng dẫn sử dụng này rồi thoát
EOF
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --prefix)
            if [ "$#" -lt 2 ]; then
                echo "${E_PINK}Lỗi:${E_RESET} Cờ --prefix yêu cầu truyền đường dẫn thư mục." >&2
                echo "${E_CYAN}Cách sửa:${E_RESET} Truyền thêm đường dẫn, ví dụ: $0 --prefix /usr/local" >&2
                exit 1
            fi
            PREFIX="$2"
            shift 2
            ;;
        --prefix=*)
            PREFIX="${1#*=}"
            shift
            ;;
        --user)
            USER_MODE=1
            shift
            ;;
        --no-compile)
            NO_COMPILE=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "${E_PINK}Lỗi:${E_RESET} Tham số không hợp lệ '$1'." >&2
            echo "${E_CYAN}Cách sửa:${E_RESET} Chạy '$0 --help' để xem danh sách tùy chọn hợp lệ." >&2
            exit 1
            ;;
    esac
done

if [ -z "$PREFIX" ]; then
    if [ "$USER_MODE" -eq 1 ] || [ "$(id -u)" -ne 0 ]; then
        PREFIX="${HOME}/.local"
    else
        PREFIX="/usr/local"
    fi
fi

if [ ! -f "$SRC_PY" ]; then
    echo "${E_PINK}Lỗi:${E_RESET} Không tìm thấy tệp tin nguồn andress.py trong thư mục '${SCRIPT_DIR}'." >&2
    echo "${E_CYAN}Cách sửa:${E_RESET} Giải nén lại gói andress hoặc chạy install.sh từ đúng thư mục chứa andress.py." >&2
    exit 1
fi

# Kiểm tra Python 3
if ! command -v python3 >/dev/null 2>&1; then
    echo "${E_PINK}Lỗi:${E_RESET} Thiếu python3 trên hệ thống." >&2
    echo "${E_CYAN}Cách sửa:${E_RESET} Cài đặt python3, python3-cryptography và gcc theo bản phân phối Linux đang dùng:" >&2
    echo "  Debian/Ubuntu : sudo apt update && sudo apt install -y python3 python3-cryptography gcc" >&2
    echo "  Fedora/RHEL   : sudo dnf install -y python3 python3-cryptography gcc" >&2
    echo "  Arch/Manjaro  : sudo pacman -S --needed python python-cryptography gcc" >&2
    echo "  openSUSE      : sudo zypper install -y python3 python3-cryptography gcc" >&2
    echo "  Alpine Linux  : sudo apk add python3 py3-cryptography gcc musl-dev" >&2
    exit 1
fi

# Kiểm tra thư viện python3-cryptography
if ! python3 -c "import cryptography" >/dev/null 2>&1; then
    echo "${E_PINK}Lỗi:${E_RESET} Thiếu thư viện Python 'cryptography' (cần thiết để ký APK v1/v2)." >&2
    echo "${E_CYAN}Cách sửa:${E_RESET} Cài đặt qua trình quản lý gói hoặc pip:" >&2
    echo "  Debian/Ubuntu : sudo apt install -y python3-cryptography" >&2
    echo "  Fedora/RHEL   : sudo dnf install -y python3-cryptography" >&2
    echo "  Arch/Manjaro  : sudo pacman -S --needed python-cryptography" >&2
    echo "  openSUSE      : sudo zypper install -y python3-cryptography" >&2
    echo "  Alpine Linux  : sudo apk add py3-cryptography" >&2
    echo "  pip           : python3 -m pip install --user cryptography" >&2
    exit 1
fi

BIN_DIR="${PREFIX}/bin"
SHARE_DIR="${PREFIX}/share/${APP_NAME}"

echo "${C_CYAN}[*]${C_RESET} Đang cài đặt ${APP_NAME} vào thư mục ${PREFIX}..."
mkdir -p "$BIN_DIR" "$SHARE_DIR"

cp "$SRC_PY" "${SHARE_DIR}/andress.py"
chmod 0755 "${SHARE_DIR}/andress.py"

if [ "$NO_COMPILE" -eq 0 ] && command -v gcc >/dev/null 2>&1; then
    echo "${C_CYAN}[*]${C_RESET} Đang biên dịch động cơ C11 Optimal Deflate (andress-engine)..."
    TMP_C="$(mktemp "${TMPDIR:-/tmp}/andress_engine.XXXXXX.c")"
    trap 'rm -f "$TMP_C"' EXIT INT TERM
    python3 - "${SHARE_DIR}/andress.py" "$TMP_C" <<'PYEOF'
import sys
with open(sys.argv[1], "r", encoding="utf-8") as f:
    src = f.read()
c_code = src.split('ZOPFLI_OPT_C = r"""\n', 1)[1].split('\n"""', 1)[0]
with open(sys.argv[2], "w", encoding="utf-8") as f:
    f.write(c_code)
PYEOF
    if gcc -std=c11 -O3 -Wall -Wextra -Wpedantic -o "${SHARE_DIR}/andress-engine" "$TMP_C"; then
        chmod 0755 "${SHARE_DIR}/andress-engine"
        echo "${C_GREEN}[+]${C_RESET} Đã biên dịch thành công ${SHARE_DIR}/andress-engine"
    else
        echo "${C_AMBER}[!]${C_RESET} Cảnh báo: Biên dịch bằng gcc thất bại; andress sẽ dùng zlib -9 dự phòng." >&2
    fi
    rm -f "$TMP_C"
    trap - EXIT INT TERM
elif [ "$NO_COMPILE" -eq 0 ]; then
    echo "${C_AMBER}[!]${C_RESET} Cảnh báo: Không tìm thấy gcc; andress sẽ tự biên dịch ở lần chạy đầu nếu có gcc hoặc dùng zlib -9 dự phòng."
    echo "    Để đạt tỷ lệ nén cao nhất, hãy cài đặt gcc:"
    echo "    Debian/Ubuntu: sudo apt install -y gcc | Fedora: sudo dnf install -y gcc | Arch: sudo pacman -S gcc | Alpine: sudo apk add gcc musl-dev"
fi

cat > "${BIN_DIR}/${APP_NAME}" <<EOF
#!/bin/sh
exec python3 "${SHARE_DIR}/andress.py" "\$@"
EOF
chmod 0755 "${BIN_DIR}/${APP_NAME}"

echo "${C_GREEN}[+]${C_RESET} Cài đặt hoàn tất tại: ${BIN_DIR}/${APP_NAME}"
case ":${PATH}:" in
    *":${BIN_DIR}:"*)
        echo "${C_GREEN}[+]${C_RESET} Chạy 'andress --help' để xem hướng dẫn sử dụng."
        ;;
    *)
        echo "${C_AMBER}[!]${C_RESET} Lưu ý: Thư mục ${BIN_DIR} chưa có trong biến môi trường PATH."
        echo "    Thêm dòng sau vào tệp tin cấu hình shell (~/.bashrc, ~/.zshrc hoặc ~/.profile):"
        echo "    export PATH=\"${BIN_DIR}:\$PATH\""
        ;;
esac
