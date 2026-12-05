#!/bin/sh
set -eu

if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ]; then
    echo "This build script requires a native macOS arm64 host." >&2
    exit 1
fi

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
deps="$root/build/webgpu-deps"
revision=191266babfb75ff45a9e810daee84d16c8da5494

mkdir -p "$deps"
if [ ! -e "$deps/dawn" ]; then
    git init "$deps/dawn"
    git -C "$deps/dawn" remote add origin https://dawn.googlesource.com/dawn
fi
if [ -n "$(git -C "$deps/dawn" status --porcelain --untracked-files=no)" ]; then
    echo "Refusing to overwrite modifications in $deps/dawn." >&2
    exit 1
fi
if ! git -C "$deps/dawn" cat-file -e "$revision^{commit}" 2>/dev/null; then
    git -C "$deps/dawn" fetch --depth 1 origin "$revision"
fi
git -C "$deps/dawn" switch --detach "$revision"

cmake -S "$deps/dawn" -B "$deps/dawn-arm64" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_INSTALL_PREFIX="$deps/install-arm64" \
    -DDAWN_FETCH_DEPENDENCIES=ON \
    -DDAWN_ENABLE_INSTALL=ON \
    -DDAWN_ENABLE_METAL=ON \
    -DDAWN_ENABLE_NULL=OFF \
    -DDAWN_ENABLE_DESKTOP_GL=OFF \
    -DDAWN_ENABLE_OPENGLES=OFF \
    -DDAWN_ENABLE_VULKAN=OFF \
    -DDAWN_BUILD_SAMPLES=OFF \
    -DDAWN_BUILD_TESTS=OFF \
    -DDAWN_BUILD_BENCHMARKS=OFF \
    -DDAWN_BUILD_PROTOBUF=OFF \
    -DDAWN_USE_GLFW=OFF \
    -DTINT_BUILD_TESTS=OFF \
    -DTINT_BUILD_CMD_TOOLS=OFF \
    -DTINT_BUILD_IR_BINARY=OFF \
    -DTINT_BUILD_SPV_READER=OFF \
    -DTINT_BUILD_SPV_WRITER=OFF \
    -DTINT_BUILD_GLSL_WRITER=OFF \
    -DTINT_BUILD_GLSL_VALIDATOR=OFF \
    -DTINT_BUILD_HLSL_WRITER=OFF
cmake --build "$deps/dawn-arm64" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-6}"
cmake --install "$deps/dawn-arm64"
