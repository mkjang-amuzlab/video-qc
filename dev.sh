#!/usr/bin/env bash
# Sync sources to the build server and run a command in the vqa-dev container.
#   ./dev.sh                 configure + build + test
#   ./dev.sh ffmpeg -version any command inside the container (cwd = project root)
#   VQA_RUN_ARGS="-p 8090:8090" ./dev.sh python3 tools/webui.py   extra docker run args (test web UI)
set -euo pipefail
HOST=${VQA_HOST:-192.168.0.246}
DIR=${VQA_DIR:-vqa}
IMG=${VQA_IMAGE:-vqa-dev}
cd "$(dirname "$0")"

# ponytail: one-way tar sync, deleted files linger remotely; switch to rsync if that bites.
files=$(ls -d Dockerfile .dockerignore CMakeLists.txt src tests models tools 2>/dev/null || true)
tar -czf - $files | ssh "$HOST" "mkdir -p $DIR && tar -xzf - -C $DIR"

if [ $# -eq 0 ]; then
  set -- bash -c 'cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build --output-on-failure'
fi
ssh "$HOST" "cd $DIR && docker build -q -t $IMG . >/dev/null && \
  docker run --rm ${VQA_RUN_ARGS:-} -u \$(id -u):\$(id -g) -v \$PWD:/src $IMG $(printf '%q ' "$@")"
