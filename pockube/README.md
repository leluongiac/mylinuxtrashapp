# Pockube Native Linux (C++20 / OpenGL / GLFW)

Ứng dụng Linux native render khối Pockube bằng **OpenGL 3.3 Core + GLFW** (không cần GLEW hay GLM, chạy native trên cả **Wayland** lẫn **X11**), tuân thủ chuẩn **C++20 an toàn** và kiểm tra bằng **ASan + UBSan**.

## 1. Cài đặt thư viện (đa Distro)

```bash
chmod +x scripts/install-deps.sh scripts/build-appimage.sh
./scripts/install-deps.sh
```

## 2. Build, Kiểm thử & Cài đặt

```bash
make test                # Chạy unit test với ASan + UBSan + -Werror
make test-release        # Chạy unit test với -O2 -DNDEBUG -Werror
make && ./pockube       # Build & chạy trực tiếp
sudo make install        # Cài vào /usr/local/bin + menu ứng dụng (.desktop)
```

Đóng gói thành **Arch Package** (`makepkg`):
```bash
make dist && mv pockube-1.0.0.tar.gz packaging/
cd packaging && makepkg -si
```

Hoặc đóng gói bản **Portable / AppImage** (mang sang distro khác chạy luôn):
```bash
./scripts/build-appimage.sh
```

## 3. Điều khiển (Tương đối theo góc nhìn camera)

- **Kéo chuột trái**: Xoay góc nhìn (Orbit camera)
- **Cuộn chuột**: Phóng to / thu nhỏ
- **`W` / `S`**: Xoay mặt Trên / Dưới (theo góc nhìn hiện tại)
- **`D` / `A`**: Xoay mặt Phải / Trái (theo góc nhìn hiện tại)
- **`E` / `Q`**: Xoay mặt Trước / Sau (theo góc nhìn hiện tại)
- **Giữ `Shift` hoặc `Chuột phải`**: Xoay ngược chiều kim đồng hồ (`'`)
- **`Space`**: Xáo trộn ngẫu nhiên (14 bước)
- **`R` hoặc `Enter`**: Tự động giải tối ưu (IDA*)
- **`Z`**: Hoàn tác (Undo) bước vừa xoay
- **`X`**: Reset về trạng thái đã giải
- **`C`**: Reset góc nhìn camera
- **`Esc`**: Thoát
