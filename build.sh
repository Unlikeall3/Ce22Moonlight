#!/usr/bin/env bash
# Сборка moonlight-embedded с декодером Amlogic (amcodec) для CoreELEC 22 (aarch64).
# Запускать на aarch64 Linux (Ubuntu 24.04): GitHub Actions ubuntu-24.04-arm или Docker --platform linux/arm64.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-$HERE/_work}"
ML_REF="${ML_REF:-33142e58ebd576085a076f4ce24881d20b3c4ef5}"
AMC_URL="https://sources.coreelec.org/libamcodec-aarch64-d28bf07facc8727de52ba1f70c1362f9e19adc25.tar.xz"
AMC_SHA="53134b39125ac5c3d4338cde57c6ec444154628fe17dc1a808a98ef171b2914e"
SUDO=""; [ "$(id -u)" != 0 ] && SUDO=sudo
[ "$(uname -m)" = aarch64 ] || { echo "нужен aarch64 (сейчас $(uname -m))"; exit 1; }

$SUDO apt-get update -y
$SUDO DEBIAN_FRONTEND=noninteractive apt-get install -y build-essential cmake git pkg-config curl xz-utils patchelf zip \
  libcurl4-openssl-dev libssl-dev libopus-dev libasound2-dev libpulse-dev libevdev-dev libudev-dev \
  libavahi-client-dev uuid-dev libexpat1-dev

mkdir -p "$WORK"; cd "$WORK"
# 1) libamcodec (заголовки + .so) — тот же архив, что использует сборка CoreELEC
if [ ! -d amc ]; then
  curl -fL -o amc.tar.xz "$AMC_URL"
  echo "$AMC_SHA  amc.tar.xz" | sha256sum -c -
  mkdir amc && tar -xf amc.tar.xz -C amc
fi
AMC_H="$(find "$WORK/amc" -name codec.h | head -1)"; AMC_SO="$(find "$WORK/amc" -name 'libamcodec.so*' | head -1)"
[ -n "$AMC_H" ] && [ -n "$AMC_SO" ] || { echo "в архиве libamcodec нет codec.h/libamcodec.so"; find "$WORK/amc" | head -50; exit 1; }
AMC_INC="$(dirname "$AMC_H")"
echo "== libamcodec: $AMC_INC , $AMC_SO"
# как в сборке CoreELEC: заголовки и библиотека — в системные пути (cmake ищет там же)
$SUDO mkdir -p /usr/include/amcodec /usr/lib/aml_libs
$SUDO cp -r "$AMC_INC"/. /usr/include/amcodec/
$SUDO cp -P "$(dirname "$AMC_SO")"/libamcodec.so* /usr/lib/aml_libs/
echo "== варианты видеопути в codec.h:"; grep -rhn "FRAME_BASE_PATH\|STREAM_TYPE_FRAME\|dec_mode\|video_path" "$AMC_INC" | head -30 || true

# 1b) libcurl статически: у CoreELEC свой libcurl без версионных символов CURL_OPENSSL_4 (из-за них «version CURL_OPENSSL_4 not found»)
if [ ! -f "$WORK/curl-inst/lib/libcurl.a" ]; then
  git clone --depth 1 --branch curl-8_11_1 https://github.com/curl/curl curl-src
  cmake -S curl-src -B curl-build -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON \
    -DCURL_USE_OPENSSL=ON -DCURL_USE_LIBPSL=OFF -DUSE_NGHTTP2=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF -DUSE_LIBIDN2=OFF \
    -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DCURL_DISABLE_LDAP=ON -DCURL_DISABLE_LDAPS=ON -DCURL_USE_GSSAPI=OFF \
    -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DENABLE_CURL_MANUAL=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DCMAKE_INSTALL_PREFIX="$WORK/curl-inst"
  cmake --build curl-build -j"$(nproc)" && cmake --install curl-build
fi

# 2) исходники moonlight-embedded
if [ ! -d ml ]; then
  git clone https://github.com/moonlight-stream/moonlight-embedded ml
  git -C ml checkout "$ML_REF"
  git -C ml submodule update --init --recursive
fi
cp "$HERE/patch/aml.c" ml/src/video/aml.c

# 3) сборка
rm -rf ml/build && mkdir ml/build && cd ml/build
cmake .. -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DENABLE_FFMPEG=OFF -DENABLE_CEC=OFF -DENABLE_SDL=OFF \
  -DCURL_INCLUDE_DIR="$WORK/curl-inst/include" -DCURL_LIBRARY="$WORK/curl-inst/lib/libcurl.a" \
  -DCMAKE_C_STANDARD_LIBRARIES="-lssl -lcrypto -lz -lpthread" \
  -DAMLOGIC_INCLUDE_DIR="$AMC_INC" -DAMCODEC_LIBRARY="$AMC_SO" \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,--allow-shlib-undefined" -DCMAKE_EXE_LINKER_FLAGS="-Wl,--allow-shlib-undefined"
make -j"$(nproc)"
AML="$(find . -name 'libmoonlight-aml.so*' | head -1)"
[ -n "$AML" ] || { echo "ОШИБКА: libmoonlight-aml.so не собрался (не найден AMLOGIC)"; exit 1; }

# 4) пакет moonlight64/{bin,lib}
OUT="$WORK/moonlight64"; rm -rf "$OUT"; mkdir -p "$OUT/bin" "$OUT/lib"
cp -P moonlight "$OUT/bin/" 2>/dev/null || cp -P "$(find . -maxdepth 2 -name moonlight -type f | head -1)" "$OUT/bin/"
find . -name '*.so*' ! -path './CMakeFiles/*' -exec cp -P {} "$OUT/lib/" \;
cp -L "$(ldconfig -p | awk '/libopus.so.0 .*aarch64/{print $NF; exit}')" "$OUT/lib/libopus.so.0"
cp "$WORK/ml/third_party/SDL_GameControllerDB/gamecontrollerdb.txt" "$OUT/bin/" 2>/dev/null || true
cp "$WORK/ml/moonlight.conf" "$OUT/bin/" 2>/dev/null || true
for f in "$OUT"/bin/moonlight "$OUT"/lib/*.so*; do [ -L "$f" ] || patchelf --set-rpath '$ORIGIN/../lib:$ORIGIN' "$f" 2>/dev/null || true; done
{ echo "moonlight-embedded $ML_REF + aml.c (CE22 frame-mode ladder)"; echo "built $(date -u +%FT%TZ) on $(uname -m)";
  echo "AML plugin: $AML"; } > "$OUT/BUILD_INFO.txt"
( cd "$OUT"; for f in bin/moonlight lib/*.so*; do [ -L "$f" ] || strings -a "$f" | grep -o 'GLIBC_2\.[0-9]*'; done | sort -t. -k2 -n -u | tail -1 > GLIBC_NEEDED.txt )
cd "$WORK" && rm -f moonlight64-ce22.zip && zip -qr moonlight64-ce22.zip moonlight64
echo "== проверка: libgamestream не должна требовать CURL_OPENSSL_*:"; ! (strings -a "$OUT"/lib/libgamestream.so* | grep -q "CURL_OPENSSL") || { echo "ОШИБКА: остались символы CURL_OPENSSL"; exit 1; }
echo "ГОТОВО: $WORK/moonlight64-ce22.zip"; ls -la "$WORK/moonlight64/lib" | head -30
