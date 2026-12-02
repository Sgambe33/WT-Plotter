# Windows x86_64 cross-build environment: MinGW-w64 GCC on Linux.
FROM fedora:42

ARG CMAKE_VERSION=3.31.6

RUN dnf install -y --setopt=install_weak_deps=False \
        git make ninja-build python3 curl tar file \
        mingw64-gcc mingw64-gcc-c++ mingw64-winpthreads-static mingw64-headers \
    && dnf clean all

# The parser includes <Windows.h>; MinGW's header is lower-case
RUN inc=/usr/x86_64-w64-mingw32/sys-root/mingw/include \
    && ln -s windows.h "$inc/Windows.h"

RUN curl -fsSL "https://github.com/Kitware/CMake/releases/download/v${CMAKE_VERSION}/cmake-${CMAKE_VERSION}-linux-x86_64.tar.gz" \
        | tar -xz -C /opt \
    && ln -s /opt/cmake-${CMAKE_VERSION}-linux-x86_64/bin/* /usr/local/bin/

RUN git config --system --add safe.directory '*'
WORKDIR /src
