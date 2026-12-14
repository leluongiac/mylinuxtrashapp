#!/bin/sh
# Trình gỡ cài đặt andress — Kịch bản POSIX shell tương thích mọi bản phân phối Linux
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
PREFIX=""
PURGE_CACHE=0

usage() {
    cat <<EOF
Cách dùng: $0 [TÙY_CHỌN]

Tùy chọn:
  --prefix <DIR>   Gỡ cài đặt khỏi thư mục gốc chỉ định (mặc định: kiểm tra ~/.local và /usr/local)
  --user           Gỡ cài đặt khỏi ~/.local
  --purge-cache    Xóa thêm bộ nhớ đệm động cơ đã biên dịch trong ~/.cache/andress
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
            PREFIX="${HOME}/.local"
            shift
            ;;
        --purge-cache)
            PURGE_CACHE=1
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

remove_from_prefix() {
    p="$1"
    removed=0
    if [ -f "${p}/bin/${APP_NAME}" ]; then
        rm -f "${p}/bin/${APP_NAME}"
        echo "${C_GREEN}[+]${C_RESET} Đã xóa tệp tin ${p}/bin/${APP_NAME}"
        removed=1
    fi
    if [ -d "${p}/share/${APP_NAME}" ]; then
        rm -rf "${p}/share/${APP_NAME}"
        echo "${C_GREEN}[+]${C_RESET} Đã xóa thư mục ${p}/share/${APP_NAME}"
        removed=1
    fi
    return $((1 - removed))
}

FOUND=0
if [ -n "$PREFIX" ]; then
    if remove_from_prefix "$PREFIX"; then
        FOUND=1
    fi
else
    for cand in "${HOME}/.local" "/usr/local"; do
        if [ -f "${cand}/bin/${APP_NAME}" ] || [ -d "${cand}/share/${APP_NAME}" ]; then
            if [ ! -w "${cand}/bin" ] && [ "$(id -u)" -ne 0 ]; then
                echo "${C_AMBER}[!]${C_RESET} Cảnh báo: Thư mục ${cand} cần quyền root để xóa. Hãy chạy lại với sudo hoặc --prefix." >&2
                continue
            fi
            if remove_from_prefix "$cand"; then
                FOUND=1
            fi
        fi
    done
fi

if [ "$PURGE_CACHE" -eq 1 ]; then
    CACHE_DIR="${XDG_CACHE_HOME:-${HOME}/.cache}/${APP_NAME}"
    if [ -d "$CACHE_DIR" ]; then
        rm -rf "$CACHE_DIR"
        echo "${C_GREEN}[+]${C_RESET} Đã xóa thư mục bộ nhớ đệm ${CACHE_DIR}"
    fi
fi

if [ "$FOUND" -eq 0 ]; then
    echo "${C_CYAN}[*]${C_RESET} Không tìm thấy bản cài đặt andress nào để gỡ."
else
    echo "${C_GREEN}[+]${C_RESET} Đã gỡ cài đặt andress hoàn tất."
fi
