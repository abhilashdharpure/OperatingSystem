#!/bin/bash
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

cd ~/Project/OSDev/OperatingSystem
rm -rf build-mbedtls
SW=$HOME/Project/OSDev/ToolchainWorkspace

cmake -S mbedtls -B build-mbedtls \
  -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
  -DCMAKE_C_COMPILER=$SW/Install/bin/x86_64-linux-musl-gcc \
  -DCMAKE_C_FLAGS="--sysroot=$SW/Sysroot -fno-pie -fno-stack-protector -O2" \
  -DCMAKE_FIND_ROOT_PATH=$SW/Sysroot \
  -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
  -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF \
  -DUSE_SHARED_MBEDTLS_LIBRARY=OFF -DUSE_STATIC_MBEDTLS_LIBRARY=ON \
  -DCMAKE_INSTALL_PREFIX=$SW/Sysroot/usr

cmake --build build-mbedtls -j4
cmake --install build-mbedtls
ls $SW/Sysroot/usr/lib | grep mbed