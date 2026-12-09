#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build-release"
APPDIR="${ROOT_DIR}/dist/Pockube.AppDir"
DIST_DIR="${ROOT_DIR}/dist"

rm -rf "${BUILD_DIR}" "${APPDIR}"
mkdir -p "${DIST_DIR}"

cmake -B "${BUILD_DIR}" -S "${ROOT_DIR}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DENABLE_SANITIZERS=OFF
cmake --build "${BUILD_DIR}" -j"$(nproc)"
ctest --test-dir "${BUILD_DIR}" --output-on-failure

DESTDIR="${APPDIR}" cmake --install "${BUILD_DIR}"

# Copy desktop & icon to AppDir root (required by AppImage)
cp "${ROOT_DIR}/packaging/pockube.desktop" "${APPDIR}/pockube.desktop"
cp "${ROOT_DIR}/packaging/pockube.svg" "${APPDIR}/pockube.svg"

cat > "${APPDIR}/AppRun" << 'EOF'
#!/usr/bin/env sh
HERE="$(dirname "$(readlink -f "$0")")"
export LD_LIBRARY_PATH="${HERE}/usr/lib:${LD_LIBRARY_PATH:-}"
exec "${HERE}/usr/bin/pockube" "$@"
EOF
chmod +x "${APPDIR}/AppRun"

# Bundle non-core shared libs (e.g., libglfw) while keeping glibc/libGL/X11/Wayland from host
mkdir -p "${APPDIR}/usr/lib"
if command -v ldd >/dev/null 2>&1; then
    ldd "${APPDIR}/usr/bin/pockube" | awk '/=> \// {print $3}' | while read -r lib; do
        base="$(basename "${lib}")"
        case "${base}" in
            libglfw*)
                cp -L "${lib}" "${APPDIR}/usr/lib/"
                ;;
        esac
    done
fi

# Always create a portable .tar.gz bundle
ARCH="$(uname -m)"
TAR_PATH="${DIST_DIR}/pockube-linux-${ARCH}.tar.gz"
tar -C "${DIST_DIR}" -czf "${TAR_PATH}" "Pockube.AppDir"
echo "Created portable bundle: ${TAR_PATH}"

# If appimagetool is installed, also build a single-file AppImage
if command -v appimagetool >/dev/null 2>&1; then
    APPIMAGE_PATH="${DIST_DIR}/Pockube-${ARCH}.AppImage"
    ARCH="${ARCH}" appimagetool "${APPDIR}" "${APPIMAGE_PATH}"
    echo "Created AppImage: ${APPIMAGE_PATH}"
else
    echo "Tip: install 'appimagetool' to also generate a single-file .AppImage from ${APPDIR}."
fi
