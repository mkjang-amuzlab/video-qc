# Dev/build image with FFmpeg built from source as LGPL (no --enable-gpl).
# H.264 encoding for test samples uses OpenH264 (BSD) instead of x264 (GPL).
FROM ubuntu:24.04
ARG FFMPEG_VERSION=9.1
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build pkg-config nasm curl ca-certificates xz-utils libopenh264-dev \
    && rm -rf /var/lib/apt/lists/*
RUN curl -fsSL https://ffmpeg.org/releases/ffmpeg-${FFMPEG_VERSION}.tar.xz | tar -xJ -C /tmp \
    && cd /tmp/ffmpeg-${FFMPEG_VERSION} \
    && ./configure --prefix=/opt/ffmpeg --enable-shared --disable-static --disable-doc --disable-debug \
                   --enable-libopenh264 \
    && make -j"$(nproc)" && make install \
    && cd / && rm -rf /tmp/ffmpeg-${FFMPEG_VERSION}
ENV PATH=/opt/ffmpeg/bin:$PATH \
    PKG_CONFIG_PATH=/opt/ffmpeg/lib/pkgconfig \
    LD_LIBRARY_PATH=/opt/ffmpeg/lib
WORKDIR /src
