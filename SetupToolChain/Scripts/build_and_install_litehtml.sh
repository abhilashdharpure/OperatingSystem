
#!/bin/bash
set -e
source ./env.sh

export WLD_PREFIX=$SYSROOT/usr
export PATH=$SYSROOT/usr/bin:$PATH
export PKG_CONFIG_PATH=$SYSROOT/usr/share/pkgconfig:$SYSROOT/usr/lib/x86_64-linux-gnu/pkgconfig

cd $SOURCES

cd ~/Project/OSDev/ToolchainWorkspace
git clone --depth 1 https://github.com/litehtml/litehtml.git

SW=$PWD
cmake -S litehtml -B build-litehtml \
  -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
  -DCMAKE_C_COMPILER=$SW/Install/bin/x86_64-linux-musl-gcc \
  -DCMAKE_CXX_COMPILER=$SW/Install/bin/x86_64-linux-musl-g++ \
  -DCMAKE_C_FLAGS="--sysroot=$SW/Sysroot -fno-pie -fno-stack-protector -O2" \
  -DCMAKE_CXX_FLAGS="--sysroot=$SW/Sysroot -fno-pie -fno-stack-protector -O2" \
  -DCMAKE_FIND_ROOT_PATH=$SW/Sysroot \
  -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
  -DBUILD_TESTING=OFF -DLITEHTML_BUILD_TESTING=OFF \
  -DCMAKE_INSTALL_PREFIX=$SW/Sysroot/usr


cd ~/Project/OSDev/ToolchainWorkspace
cmake --install build-litehtml
ls Sysroot/usr/lib | grep -E "litehtml|gumbo"
ls Sysroot/usr/include/litehtml | head