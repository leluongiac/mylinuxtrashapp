# Minimal Pomodoro (v1.0.0 Stable)

Ứng dụng đồng hồ Pomodoro tối giản chuẩn Linux Native, xây dựng bằng **Python + GTK 4 + Libadwaita**.

## Yêu cầu hệ thống

- Python 3.10+
- GTK 4, Libadwaita (`libadwaita-1`), PyGObject (`python3-gi`), PyCairo (`python3-gi-cairo`)

Cài đặt dependencies trên các distro phổ biến:

- **Ubuntu / Debian:**
  ```bash
  sudo apt install python3-gi python3-gi-cairo gir1.2-gtk-4.0 gir1.2-adw-1
  ```
- **Fedora:**
  ```bash
  sudo dnf install python3-gobject gtk4 libadwaita
  ```
- **Arch Linux:**
  ```bash
  sudo pacman -S python-gobject gtk4 libadwaita
  ```

## Chạy trực tiếp & Unit Tests

```bash
# Chạy unit tests
python3 -m unittest discover -s tests -v

# Chạy ứng dụng trực tiếp từ thư mục gốc
PYTHONPATH=src python3 -m minimal_pomodoro
```

## Cài đặt vào hệ thống (App Launcher)

```bash
chmod +x install.sh uninstall.sh
./install.sh
```

Sau khi cài đặt, bạn có thể mở **Minimal Pomodoro** từ Application Launcher hoặc chạy `minimal-pomodoro` trong terminal (đảm bảo `~/.local/bin` có trong `PATH`).

## Phím tắt

- `Space`: Bắt đầu / Tạm dừng
- `R`: Reset phiên hiện tại
- `S`: Bỏ qua sang phiên tiếp theo
- `Ctrl + ,`: Mở cài đặt
- `Ctrl + Q`: Thoát
