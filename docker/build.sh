#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPILE_IMAGE="${PURECCL_COMPILE_IMAGE:-pureccl-compile:ubuntu24.04}"
RUN_IMAGE="${PURECCL_RUN_IMAGE:-pureccl-run:ubuntu24.04}"

docker build -t "$COMPILE_IMAGE" -f "$ROOT/docker/Dockerfile.compile" "$ROOT/docker"
docker build -t "$RUN_IMAGE" -f "$ROOT/docker/Dockerfile.run" "$ROOT/docker"

mkdir -p "$ROOT/.pureccl/bin"
docker run --rm \
    --network none \
    --cap-drop ALL \
    --security-opt no-new-privileges \
    --user "$(id -u):$(id -g)" \
    -e HOME=/tmp \
    --read-only \
    --tmpfs /tmp:rw,nosuid,nodev,size=512m \
    --pids-limit 256 \
    --memory 1g \
    --cpus 2 \
    -v "$ROOT:/work:rw" \
    -w /work \
    "$COMPILE_IMAGE" \
    g++ -std=c++17 -Wall -Wextra \
        src/main.cpp \
        src/AlgorithmVersionManager.cpp \
        src/AlgorithmUtils.cpp \
        src/DockerSandbox.cpp \
        src/SqliteMetadataStore.cpp \
        -lsqlite3 \
        -o .pureccl/bin/algo_manager
