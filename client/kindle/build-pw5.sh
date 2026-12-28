#!/usr/bin/env bash
# Reproducible one-command cross-build for Kindle Paperwhite 5 (5.16.3 - 5.19.x, armhf)
# No Docker or sudo required on Linux / WSL2!
#
# Usage (from anywhere in the repo):
#   ./client/kindle/build-pw5.sh
#
# Optional env vars:
#   KINDLE_BUILD_DIR  Cache directory for toolchain/deps (default: <repo>/.kindle-build-cache)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
CORE_DIR="${REPO_ROOT}/client/core"
BUILD_CACHE="${KINDLE_BUILD_DIR:-${REPO_ROOT}/.kindle-build-cache}"
DL_DIR="${BUILD_CACHE}/downloads"
SYSROOT="${BUILD_CACHE}/sysroot"
TC_BIN="${BUILD_CACHE}/x-tools/arm-kindlehf-linux-gnueabihf/bin"
JOBS="$(nproc 2>/dev/null || echo 4)"

mkdir -p "${DL_DIR}" "${SYSROOT}/include" "${SYSROOT}/lib"

echo "==> Build cache: ${BUILD_CACHE}"

# 1. KOReader koxtoolchain kindlehf (targets Kindle 5.16.3 - 5.19.x armhf, max GLIBC_2.17)
if [ ! -x "${TC_BIN}/arm-kindlehf-linux-gnueabihf-gcc" ]; then
    echo "==> Downloading koxtoolchain kindlehf (2026.08)..."
    curl -fSL -o "${DL_DIR}/kindlehf.tar.zst" \
        "https://github.com/koreader/koxtoolchain/releases/download/2026.08/kindlehf.tar.zst"
    echo "==> Extracting kindlehf toolchain..."
    if command -v zstd >/dev/null 2>&1; then
        zstd -dc "${DL_DIR}/kindlehf.tar.zst" | tar -x -C "${BUILD_CACHE}"
    else
        python3 -c "
import compression.zstd, tarfile
with compression.zstd.open('${DL_DIR}/kindlehf.tar.zst', 'rb') as f:
    with tarfile.open(fileobj=f, mode='r|') as tf:
        tf.extractall('${BUILD_CACHE}')
"
    fi
fi

export PATH="${TC_BIN}:${PATH}"

# 2. FBInk minimal static library (Kindle target + image/raw_data support)
if [ ! -f "${SYSROOT}/lib/libfbink.a" ]; then
    echo "==> Building FBInk static library..."
    if [ ! -d "${BUILD_CACHE}/FBInk" ]; then
        git clone --depth 1 https://github.com/NiLuJe/FBInk.git "${BUILD_CACHE}/FBInk"
    fi
    git -C "${BUILD_CACHE}/FBInk" submodule update --init --depth 1 stb
    (
        cd "${BUILD_CACHE}/FBInk"
        touch libi2c.built
        make CC=arm-kindlehf-linux-gnueabihf-gcc AR=arm-kindlehf-linux-gnueabihf-ar \
             KINDLE=1 STATIC=1 RELEASE=1 MINIMAL=1 IMAGE=1 \
             CFLAGS="-mcpu=cortex-a53 -mfpu=neon-fp-armv8 -mfloat-abi=hard -O3" \
             -j"${JOBS}" staticlib
        cp fbink.h "${SYSROOT}/include/"
        cp Release/libfbink.a "${SYSROOT}/lib/"
    )
fi

# 3. OpenSSL 3.0.15 static libraries
if [ ! -f "${SYSROOT}/lib/libssl.a" ] || [ ! -f "${SYSROOT}/lib/libcrypto.a" ]; then
    echo "==> Building OpenSSL 3.0.15 static libraries..."
    if [ ! -f "${DL_DIR}/openssl-3.0.15.tar.gz" ]; then
        curl -fSL -o "${DL_DIR}/openssl-3.0.15.tar.gz" \
            "https://github.com/openssl/openssl/releases/download/openssl-3.0.15/openssl-3.0.15.tar.gz"
    fi
    if [ ! -d "${BUILD_CACHE}/openssl-3.0.15" ]; then
        tar -xf "${DL_DIR}/openssl-3.0.15.tar.gz" -C "${BUILD_CACHE}"
    fi
    (
        cd "${BUILD_CACHE}/openssl-3.0.15"
        ./Configure linux-armv4 no-shared no-dso no-tests \
            --cross-compile-prefix=arm-kindlehf-linux-gnueabihf- \
            --prefix="${SYSROOT}" \
            -mcpu=cortex-a53 -mfpu=neon-fp-armv8 -mfloat-abi=hard -O3
        make -j"${JOBS}" build_libs
        make install_dev
    )
fi

# 4. Minimal H.264-only FFmpeg 6.1.2 static libraries with ARM NEON
if [ ! -f "${SYSROOT}/lib/libavcodec.a" ] || [ ! -f "${SYSROOT}/lib/libavutil.a" ]; then
    echo "==> Building minimal H.264 FFmpeg 6.1.2 static libraries..."
    if [ ! -f "${DL_DIR}/ffmpeg-6.1.2.tar.xz" ]; then
        curl -fSL -o "${DL_DIR}/ffmpeg-6.1.2.tar.xz" \
            "https://ffmpeg.org/releases/ffmpeg-6.1.2.tar.xz"
    fi
    if [ ! -d "${BUILD_CACHE}/ffmpeg-6.1.2" ]; then
        tar -xf "${DL_DIR}/ffmpeg-6.1.2.tar.xz" -C "${BUILD_CACHE}"
    fi
    (
        cd "${BUILD_CACHE}/ffmpeg-6.1.2"
        ./configure \
            --prefix="${SYSROOT}" \
            --enable-cross-compile \
            --cross-prefix=arm-kindlehf-linux-gnueabihf- \
            --arch=arm --cpu=cortex-a53 --target-os=linux \
            --extra-cflags="-mcpu=cortex-a53 -mfpu=neon-fp-armv8 -mfloat-abi=hard -O3" \
            --enable-neon --enable-static --disable-shared \
            --disable-programs --disable-doc --disable-everything \
            --enable-decoder=h264 --enable-parser=h264 --enable-pthreads \
            --disable-avdevice --disable-avformat --disable-swscale \
            --disable-swresample --disable-avfilter --disable-network \
            --disable-zlib --disable-bzlib --disable-iconv
        make -j"${JOBS}"
        make install
    )
fi

# 5. Compile & link surf-kindle using shared client/core
echo "==> Compiling surf-kindle for Kindle Paperwhite 5 (armhf)..."
mkdir -p "${SCRIPT_DIR}/build-pw5"
arm-kindlehf-linux-gnueabihf-gcc \
    -std=c99 -D_GNU_SOURCE -DFBINK_FOR_KINDLE \
    -mcpu=cortex-a53 -mfpu=neon-fp-armv8 -mfloat-abi=hard -O3 -pipe \
    -Wall -Wextra -Wno-unused-parameter \
    -I"${SCRIPT_DIR}/src" -I"${CORE_DIR}/include" -I"${SYSROOT}/include" \
    "${SCRIPT_DIR}"/src/*.c \
    "${CORE_DIR}"/src/*.c \
    "${SYSROOT}/lib/libfbink.a" \
    "${SYSROOT}/lib/libavcodec.a" \
    "${SYSROOT}/lib/libavutil.a" \
    "${SYSROOT}/lib/libssl.a" \
    "${SYSROOT}/lib/libcrypto.a" \
    -lpthread -lm -ldl -lrt -Wl,--gc-sections \
    -o "${SCRIPT_DIR}/build-pw5/surf-kindle"

arm-kindlehf-linux-gnueabihf-strip "${SCRIPT_DIR}/build-pw5/surf-kindle"

# 5b. Package prebuilt svkbd-mobile-intl (if present in build cache; built against PW5 X11 libs)
if [ -f "${BUILD_CACHE}/svkbd/svkbd-mobile-intl" ]; then
    cp "${BUILD_CACHE}/svkbd/svkbd-mobile-intl" "${SCRIPT_DIR}/build-pw5/svkbd-mobile-intl"
    arm-kindlehf-linux-gnueabihf-strip "${SCRIPT_DIR}/build-pw5/svkbd-mobile-intl"
fi

# 6. Verify ELF binaries & max glibc symbols
echo "==> Verifying ELF binaries..."
arm-kindlehf-linux-gnueabihf-readelf -h "${SCRIPT_DIR}/build-pw5/surf-kindle" | grep -E 'Class:|Machine:|Flags:'
echo "    surf-kindle max GLIBC: $(arm-kindlehf-linux-gnueabihf-readelf -V "${SCRIPT_DIR}/build-pw5/surf-kindle" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -n 1)"
if [ -f "${SCRIPT_DIR}/build-pw5/svkbd-mobile-intl" ]; then
    arm-kindlehf-linux-gnueabihf-readelf -h "${SCRIPT_DIR}/build-pw5/svkbd-mobile-intl" | grep -E 'Class:|Machine:|Flags:'
    echo "    svkbd-mobile-intl max GLIBC: $(arm-kindlehf-linux-gnueabihf-readelf -V "${SCRIPT_DIR}/build-pw5/svkbd-mobile-intl" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -n 1)"
fi

# 7. Assemble ready-to-copy Kindle /mnt/us/ release tree + zip
echo "==> Packaging Kindle release..."
OUT_ROOT="${SCRIPT_DIR}/out/kindle-root"
rm -rf "${SCRIPT_DIR}/out"
mkdir -p "${OUT_ROOT}/documents" "${OUT_ROOT}/extensions/surf/bin" "${OUT_ROOT}/extensions/surf/data"
cp -r "${SCRIPT_DIR}/packaging/kindle/documents/"* "${OUT_ROOT}/documents/"
cp -r "${SCRIPT_DIR}/packaging/kindle/extensions/surf/"* "${OUT_ROOT}/extensions/surf/"
cp "${SCRIPT_DIR}/build-pw5/surf-kindle" "${OUT_ROOT}/extensions/surf/bin/surf-kindle"
if [ -f "${SCRIPT_DIR}/build-pw5/svkbd-mobile-intl" ]; then
    cp "${SCRIPT_DIR}/build-pw5/svkbd-mobile-intl" "${OUT_ROOT}/extensions/surf/bin/svkbd-mobile-intl"
fi
chmod 755 "${OUT_ROOT}/documents/"*.sh \
          "${OUT_ROOT}/extensions/surf/"*.sh \
          "${OUT_ROOT}/extensions/surf/bin/"*

python3 -c "
import zipfile, pathlib
root = pathlib.Path('${OUT_ROOT}')
zpath = pathlib.Path('${SCRIPT_DIR}/out/surf-kindle-pw5-5.19.zip')
with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED) as zf:
    for p in sorted(root.rglob('*')):
        if p.is_file():
            arc = p.relative_to(root).as_posix()
            zi = zipfile.ZipInfo(arc)
            zi.external_attr = (p.stat().st_mode & 0xFFFF) << 16
            zi.compress_type = zipfile.ZIP_DEFLATED
            zf.writestr(zi, p.read_bytes())
print('==> Done:', zpath, '(%d bytes)' % zpath.stat().st_size)
"
