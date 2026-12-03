FROM cachyos/cachyos:latest

# vulkan-swrast: lavapipe, the cpu vulkan driver of mesa
# vulkan-validation-layers: debug builds enable them with synchronization validation
# shaderc: glslc of the GLSL language, the build compiles the shaders
# wayland, libxkbcommon: the RGFW Wayland backend of cgfw, the vcpkg ports of them are empty on linux
RUN pacman -Syu --noconfirm && \
    pacman -S --noconfirm \
    base-devel \
    cmake \
    ninja \
    git \
    gcc \
    clang \
    lld \
    python \
    curl \
    zip \
    unzip \
    tar \
    vulkan-icd-loader \
    vulkan-swrast \
    vulkan-validation-layers \
    shaderc \
    wayland \
    libxkbcommon

# our fork of buildcache: correct precompiled headers of gcc and clang
#TEMP back to the package when upstream has the fix
ARG BUILDCACHE_URL=https://github.com/codethinki/buildcache/releases/download/v0.33.2-cth.1
RUN curl -fsSL $BUILDCACHE_URL/buildcache-linux-amd64.tar.gz | tar -xz -C /opt && \
    ln -s /opt/buildcache/bin/buildcache /usr/local/bin/buildcache && \
    buildcache --version

# the tests run on lavapipe, also if another driver is installed
ENV VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json
