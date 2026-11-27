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
# ONNX Runtime (MIT), official Microsoft CPU build from the NuGet package Microsoft.ML.OnnxRuntime
# (github.com/microsoft/onnxruntime release tarballs were unreachable from the build server).
ARG ORT_VERSION=1.22.0
ARG ORT_SHA256=d571e63a2329baacb713f441e65ad75284de354db6e1ac435fe4bebbb417986a
RUN apt-get update && apt-get install -y --no-install-recommends unzip && rm -rf /var/lib/apt/lists/* \
    && curl -fsSL -o /tmp/ort.nupkg https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${ORT_VERSION}/microsoft.ml.onnxruntime.${ORT_VERSION}.nupkg \
    && echo "${ORT_SHA256}  /tmp/ort.nupkg" | sha256sum -c - \
    && mkdir -p /opt/onnxruntime/include /opt/onnxruntime/lib \
    && unzip -q -j /tmp/ort.nupkg 'build/native/include/*' -d /opt/onnxruntime/include \
    && unzip -q -j /tmp/ort.nupkg 'runtimes/linux-x64/native/libonnxruntime.so' LICENSE -d /opt/onnxruntime/lib \
    && ln -s libonnxruntime.so /opt/onnxruntime/lib/libonnxruntime.so.1 \
    && rm /tmp/ort.nupkg
ENV LD_LIBRARY_PATH=/opt/ffmpeg/lib:/opt/onnxruntime/lib
# --pdf: WeasyPrint (BSD) renders the HTML report to PDF; Noto CJK for Korean text.
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends weasyprint fonts-noto-cjk \
    && rm -rf /var/lib/apt/lists/*
