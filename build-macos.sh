#!/bin/bash
# Builds a universal (Apple Silicon + Intel) jedGB with static SDL2.
# Run from the jedGB folder:  bash build-macos.sh
# Needs: xcode-select --install   and   brew install cmake
set -euo pipefail

VER=27.0
SDL=2.30.9
MIN=11.0
ARCHS="-arch arm64 -arch x86_64"
ROOT="$PWD"
W="$ROOT/build-macos"

[ -f src/main.cpp ] || { echo "Run this from the jedGB folder."; exit 1; }
mkdir -p "$W/obj" "$W/dist/jedGB"

cd "$W"
[ -d "SDL2-$SDL" ] || curl -L "https://github.com/libsdl-org/SDL/releases/download/release-$SDL/SDL2-$SDL.tar.gz" | tar xz
cmake -S "SDL2-$SDL" -B sdl -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=OFF -DSDL_STATIC=ON \
  -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=$MIN \
  -DCMAKE_INSTALL_PREFIX="$W/sdlp"
cmake --build sdl -j "$(sysctl -n hw.ncpu)"
cmake --install sdl
cd "$ROOT"

FLAGS="$ARCHS -mmacosx-version-min=$MIN -O3 -DNDEBUG -Iinclude"
for f in src/*.cpp; do
  [ "$f" = src/mobile_android.cpp ] && continue
  clang++ -std=c++20 $FLAGS $("$W/sdlp/bin/sdl2-config" --cflags) -c "$f" -o "$W/obj/$(basename "$f" .cpp).o"
done
clang $FLAGS -c src/tinyfiledialogs.c -o "$W/obj/tinyfiledialogs.o"

OUT="$W/dist/jedGB"
clang++ $ARCHS -mmacosx-version-min=$MIN "$W"/obj/*.o $("$W/sdlp/bin/sdl2-config" --static-libs) -o "$OUT/jedGB"
strip "$OUT/jedGB"
codesign --force --sign - "$OUT/jedGB"      # ad-hoc signature, not notarized

cp README.md release.md LICENSE "$OUT/"
cp "$W/SDL2-$SDL/LICENSE.txt" "$OUT/SDL2-LICENSE.txt"
tar czf "jedGB-$VER-macos-universal.tar.gz" -C "$W/dist" jedGB

lipo -info "$OUT/jedGB"
echo "Done: jedGB-$VER-macos-universal.tar.gz"
