# 개발/빌드 이미지. FFmpeg은 소스에서 LGPL로 빌드함(--enable-gpl 미사용).
# 테스트 샘플의 H.264 인코딩은 x264(GPL) 대신 OpenH264(BSD)를 사용함.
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
# ONNX Runtime(MIT). NuGet 패키지 Microsoft.ML.OnnxRuntime의 Microsoft 공식 CPU 빌드를 사용함
# (빌드 서버에서 github.com/microsoft/onnxruntime 릴리스 tarball에 접근할 수 없었음).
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
# --pdf: WeasyPrint(BSD)가 HTML 리포트를 PDF로 변환함. 한글 표시용 Noto CJK 폰트 포함.
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends weasyprint fonts-noto-cjk \
    && rm -rf /var/lib/apt/lists/*
# 리포트·웹 UI 시각을 한국 시간으로 표시함(tzdata는 위 패키지에 포함됨).
ENV TZ=Asia/Seoul
