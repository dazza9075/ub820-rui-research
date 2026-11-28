#!/bin/sh
# smbfs build: libsmb2 (git 5fdd128, static, cmake + zig cc) + smbfs.c, for the UB820 (arm-linux-gnueabihf, glibc 2.20)
set -e; cd "$(dirname "$0")"
[ -f build/lib/libsmb2.a ] || { mkdir -p build; cd build; CC=$PWD/../zcc.sh cmake ../libsmb2 -DCMAKE_SYSTEM_NAME=Linux \
  -DCMAKE_SYSTEM_PROCESSOR=arm -DCMAKE_AR=$PWD/../zar.sh -DCMAKE_RANLIB=/bin/true -DBUILD_SHARED_LIBS=OFF \
  -DENABLE_EXAMPLES=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS=-Dfree=smbfs_free >/dev/null; make -j8 smb2 >/dev/null; cd ..; }
zig cc -target arm-linux-gnueabihf.2.20 -O2 -D_FILE_OFFSET_BITS=64 -Ilibsmb2/include -Ilibsmb2/include/smb2 \
  smbfs.c freewrap.c build/lib/libsmb2.a -Wl,-z,norelro -o smbfs
