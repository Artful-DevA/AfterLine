# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# Sourced by the build scripts (". packaging/vulkan-tools.sh") on Debian and
# Ubuntu. The engines' graphics card support (ggml's Vulkan backend) needs the
# Vulkan and SPIR-V headers and the glslc shader compiler. Most distributions
# package all three; Ubuntu 22.04 has no glslc and older headers. For those,
# this builds them from pinned sources on GitHub into /opt/vulkan-tools and
# points CMake at them (VULKAN_SDK, CMAKE_PREFIX_PATH).

VK_TOOLS=/opt/vulkan-tools
VK_HEADERS_TAG=v1.4.372
VK_HEADERS_COMMIT=ee0b92e09f4288aaae520d0779a456d7c64d9294
SPIRV_HEADERS_TAG=vulkan-sdk-1.4.370.0
SPIRV_HEADERS_COMMIT=fb1379425b16e58dcbdda7be0f8604a7f5cdce78
SHADERC_TAG=v2026.5
SHADERC_COMMIT=a990be083b48bd2357fe0c2db553ca92ac125494

vk_clone() {  # url tag commit dir
    rm -rf "$4"
    git clone -q --depth 1 --branch "$2" "$1" "$4"
    [ "$(git -C "$4" rev-parse HEAD)" = "$3" ] || { echo "$1: $2 is not commit $3" >&2; return 1; }
}

vk_header_version() {
    sed -n 's/^#define VK_HEADER_VERSION \([0-9]*\).*/\1/p' "$1" 2>/dev/null
}

apt-get install -y -q --no-install-recommends libvulkan-dev spirv-headers python3
apt-get install -y -q --no-install-recommends glslc 2>/dev/null || true

# Old headers (Ubuntu 22.04): newer Vulkan and SPIR-V headers, header-only.
if [ "$(vk_header_version /usr/include/vulkan/vulkan_core.h)" -lt 275 ] 2>/dev/null &&
   [ ! -f "$VK_TOOLS/include/vulkan/vulkan_core.h" ]; then
    echo "Installing the Vulkan headers ($VK_HEADERS_TAG) and SPIR-V headers ($SPIRV_HEADERS_TAG)"
    vk_clone https://github.com/KhronosGroup/Vulkan-Headers.git "$VK_HEADERS_TAG" "$VK_HEADERS_COMMIT" /tmp/vk-headers
    cmake -S /tmp/vk-headers -B /tmp/vk-headers/build -DCMAKE_INSTALL_PREFIX="$VK_TOOLS" >/dev/null
    cmake --install /tmp/vk-headers/build >/dev/null
    vk_clone https://github.com/KhronosGroup/SPIRV-Headers.git "$SPIRV_HEADERS_TAG" "$SPIRV_HEADERS_COMMIT" /tmp/spirv-headers
    cmake -S /tmp/spirv-headers -B /tmp/spirv-headers/build -DCMAKE_INSTALL_PREFIX="$VK_TOOLS" \
        -DSPIRV_HEADERS_ENABLE_TESTS=OFF >/dev/null
    cmake --install /tmp/spirv-headers/build >/dev/null
fi

if ! command -v glslc >/dev/null 2>&1 && [ ! -x "$VK_TOOLS/bin/glslc" ]; then
    echo "Building glslc (shaderc $SHADERC_TAG)"
    vk_clone https://github.com/google/shaderc.git "$SHADERC_TAG" "$SHADERC_COMMIT" /tmp/shaderc
    # Fetches glslang, SPIRV-Tools and SPIRV-Headers at the commits shaderc pins.
    (cd /tmp/shaderc && python3 utils/git-sync-deps)
    cmake -S /tmp/shaderc -B /tmp/shaderc/build -DCMAKE_BUILD_TYPE=Release -DSHADERC_SKIP_TESTS=ON \
        -DSHADERC_SKIP_EXAMPLES=ON -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DSPIRV_SKIP_TESTS=ON \
        -DSPIRV_SKIP_EXECUTABLES=ON -DENABLE_GLSLANG_BINARIES=OFF >/dev/null
    cmake --build /tmp/shaderc/build --target glslc_exe -j"$(nproc)" >/dev/null
    mkdir -p "$VK_TOOLS/bin"
    cp /tmp/shaderc/build/glslc/glslc "$VK_TOOLS/bin/glslc"
fi

if [ -d "$VK_TOOLS" ]; then
    export VULKAN_SDK="$VK_TOOLS"
    export PATH="$VK_TOOLS/bin:$PATH"
    export CMAKE_PREFIX_PATH="$VK_TOOLS${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
fi
