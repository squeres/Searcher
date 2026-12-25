#!/usr/bin/env bash
# Сборка ScreenSearch.exe в Ubuntu/Debian. Нужны пакеты:
#   git cmake mingw-w64 tesseract-ocr-rus tesseract-ocr-eng
set -euo pipefail
cd "$(dirname "$0")"
ROOT=$PWD; B=$ROOT/build; INST=$B/inst
MODELS=${TESSDATA:-/usr/share/tesseract-ocr/5/tessdata}
mkdir -p "$B"
OPT=(-DCMAKE_TOOLCHAIN_FILE="$ROOT/src/toolchain.cmake" -DCMAKE_BUILD_TYPE=Release
     -DCMAKE_INSTALL_PREFIX="$INST" -DBUILD_SHARED_LIBS=OFF -DSW_BUILD=OFF)

if [ ! -f "$INST/lib/libleptonica.a" ]; then
  [ -d "$B/leptonica" ] || git clone -q --depth 1 -b 1.85.0 https://github.com/DanBloomberg/leptonica.git "$B/leptonica"
  cmake -S "$B/leptonica" -B "$B/bl" "${OPT[@]}" -DENABLE_ZLIB=OFF -DENABLE_PNG=OFF -DENABLE_GIF=OFF \
    -DENABLE_JPEG=OFF -DENABLE_TIFF=OFF -DENABLE_WEBP=OFF -DENABLE_OPENJPEG=OFF
  cmake --build "$B/bl" -j"$(nproc)"; cmake --install "$B/bl"
fi
if [ ! -f "$B/bt/libtesseract55.a" ]; then
  [ -d "$B/tesseract" ] || git clone -q --depth 1 -b 5.5.0 https://github.com/tesseract-ocr/tesseract.git "$B/tesseract"
  cmake -S "$B/tesseract" -B "$B/bt" "${OPT[@]}" -DLEPT_TIFF_RESULT=1 -DLEPT_TIFF_RESULT__TRYRUN_OUTPUT= \
    -DBUILD_TRAINING_TOOLS=OFF -DBUILD_TESTS=OFF -DDISABLE_CURL=ON -DDISABLE_ARCHIVE=ON -DDISABLE_TIFF=ON \
    -DENABLE_NATIVE=OFF -DOPENMP_BUILD=OFF -DGRAPHICS_DISABLED=ON -DLeptonica_DIR="$INST/lib/cmake/leptonica"
  cmake --build "$B/bt" -j"$(nproc)" --target libtesseract
fi
(cd src && x86_64-w64-mingw32-windres -I "$MODELS" app.rc -O coff -o "$B/res.o")
x86_64-w64-mingw32-g++-posix -std=c++17 -O2 -Wall -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -static -s \
  -I"$INST/include" -I"$INST/include/leptonica" -I"$B/tesseract/include" -I"$B/bt/include" \
  -municode -mwindows src/main.cpp "$B/res.o" "$B/bt/libtesseract55.a" "$INST/lib/libleptonica.a" \
  -lws2_32 -lgdi32 -luser32 -lshell32 -o release/ScreenSearch.exe
ls -l release/ScreenSearch.exe
