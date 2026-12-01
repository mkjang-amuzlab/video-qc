#!/usr/bin/env bash
# 소스를 빌드 서버로 동기화하고 vqa-dev 컨테이너에서 명령을 실행함.
#   ./dev.sh                 구성 + 빌드 + 테스트
#   ./dev.sh ffmpeg -version 컨테이너 안에서 임의 명령 실행(작업 폴더 = 프로젝트 루트)
#   VQA_RUN_ARGS="-p 8090:8090" ./dev.sh python3 tools/webui.py   docker run 추가 인자(테스트용 웹 UI)
set -euo pipefail
HOST=${VQA_HOST:-192.168.0.246}
DIR=${VQA_DIR:-/home/mkjang/workspace/dev/vqa}
IMG=${VQA_IMAGE:-vqa-dev}
cd "$(dirname "$0")"

# ponytail: 단방향 tar 동기화라 로컬에서 지운 파일이 서버에 남음. 문제가 되면 rsync로 바꿀 것.
files=$(ls -d Dockerfile .dockerignore CMakeLists.txt src tests models tools 2>/dev/null || true)
tar -czf - $files | ssh "$HOST" "mkdir -p $DIR && tar -xzf - -C $DIR"

if [ $# -eq 0 ]; then
  set -- bash -c 'cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build --output-on-failure'
fi
ssh "$HOST" "cd $DIR && docker build -q -t $IMG . >/dev/null && \
  docker run --rm ${VQA_RUN_ARGS:-} -u \$(id -u):\$(id -g) -v \$PWD:/src $IMG $(printf '%q ' "$@")"
