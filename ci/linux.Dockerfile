# Linux build environment (.github/workflows/build.yml, ci/run-local.sh).
FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive
ARG CMAKE_VERSION=3.31.6
# Optional apt mirror (plain http), e.g. http://ubuntu.mirror.garr.it/ubuntu
ARG UBUNTU_MIRROR=

RUN if [ -n "$UBUNTU_MIRROR" ]; then \
        sed -i "s|http://archive.ubuntu.com/ubuntu/\?|${UBUNTU_MIRROR%/}/|g" /etc/apt/sources.list.d/ubuntu.sources; \
    fi

# GCC 14 for the parser's C++23; X11/Wayland/audio headers for SDL3
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl git make ninja-build pkg-config python3 file \
        gcc-14 g++-14 \
        libssl-dev \
        libunwind-dev libdwarf-dev libzstd-dev zlib1g-dev \
        libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
        libxkbcommon-dev libwayland-dev wayland-protocols libegl1-mesa-dev libgl1-mesa-dev libgles2-mesa-dev \
        libdrm-dev libgbm-dev libdbus-1-dev libudev-dev libasound2-dev libpulse-dev libdecor-0-dev \
    && rm -rf /var/lib/apt/lists/* \
    && update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-14 140 \
    && update-alternatives --install /usr/bin/g++ g++ /usr/bin/g++-14 140 \
    && update-alternatives --install /usr/bin/cc cc /usr/bin/gcc-14 140 \
    && update-alternatives --install /usr/bin/c++ c++ /usr/bin/g++-14 140

# The parser needs CMake >= 3.29
RUN curl -fsSL "https://github.com/Kitware/CMake/releases/download/v${CMAKE_VERSION}/cmake-${CMAKE_VERSION}-linux-x86_64.tar.gz" \
        | tar -xz -C /opt \
    && ln -s /opt/cmake-${CMAKE_VERSION}-linux-x86_64/bin/* /usr/local/bin/

# linuxdeploy builds the AppImage (run with APPIMAGE_EXTRACT_AND_RUN=1)
ARG LINUXDEPLOY_VERSION=1-alpha-20251107-1
RUN curl -fsSL -o /usr/local/bin/linuxdeploy \
        "https://github.com/linuxdeploy/linuxdeploy/releases/download/${LINUXDEPLOY_VERSION}/linuxdeploy-x86_64.AppImage" \
    && chmod +x /usr/local/bin/linuxdeploy

# The mounted checkout is owned by another uid
RUN git config --system --add safe.directory '*'
WORKDIR /src
