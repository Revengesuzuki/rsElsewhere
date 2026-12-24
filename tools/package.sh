#!/bin/sh
# Copyright (C) 2026 Revengesuzuki
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms: see NOTICE

# Builds dist/rselsewhere-VERSION-linux-x86_64.tar.gz. Needs docker.
# For a release, .github/workflows/release.yml runs this and uploads the result.
# The image has glibc 2.17, so the program starts on anything from 2014 on.
set -eu
cd "$(dirname "$0")/.."
version=$(sed -n 's/^project(rselsewhere VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)$(sed -n 's/^set(PRERELEASE "\(.*\)").*/\1/p' CMakeLists.txt)
name=rselsewhere-$version-linux-x86_64
mkdir -p "dist/$name/cpp" "dist/$name/LICENSES"

docker run --rm -v "$PWD:/src:ro" -v "$PWD/dist/$name:/out" quay.io/pypa/manylinux2014_x86_64 sh -euc '
    cmake -S /src -B /tmp/build -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc"
    cmake --build /tmp/build -j4
    /tmp/build/tests/unit
    install -s -m 755 /tmp/build/rselsewhere /out/
    needs=$(objdump -T /out/rselsewhere /tmp/build/librseclock.so | grep -o "GLIBC_[0-9.]*" | sort -Vu | tail -1)
    echo "needs $needs"
    [ "$(printf "%s\nGLIBC_2.17\n" "$needs" | sort -V | tail -1)" = GLIBC_2.17 ]'

cp README.md LICENSE NOTICE CHANGELOG.md data/UNICODE-LICENSE.txt "dist/$name/"
cp LICENSES/Apache-2.0.txt "dist/$name/LICENSES/"
cp cpp/rselsewhere.hpp cpp/rselsewhere.cmake "dist/$name/cpp/"
cd dist
tar czf "$name.tar.gz" --owner=root --group=root "$name"
sha256sum "$name.tar.gz" > SHA256SUMS.txt
cat SHA256SUMS.txt
