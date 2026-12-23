#!/bin/sh
# Fetches the two libraries the secure (TLS) connection is built from, at pinned versions, and checks them.
#   sh third_party/fetch.sh            (from the library folder; needs curl, tar with bzip2, git)
# Puts them in third_party/mbedtls and third_party/jitterentropy (not committed). Run it again after a version change.
#
#   Mbed TLS 4.1.2 (Apache-2.0): the official release archive, which includes the generated source files; checked
#     against the SHA-256 below (its sources match the signed v4.1.2 tag, commit 8808d31c).
#   jitterentropy 3.7.0 (BSD-3-Clause or GPL-2.0, we use BSD): the signed v3.7.0 tag, checked by its commit id.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cd "$here"

MBEDTLS_VERSION=4.1.2
MBEDTLS_SHA256="392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126"
MBEDTLS_URL=https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$MBEDTLS_VERSION/mbedtls-$MBEDTLS_VERSION.tar.bz2
JENT_TAG=v3.7.0
JENT_COMMIT="e783cf1c450bce4d72f95c9f9c84546a6094976a"
JENT_URL=https://github.com/smuellerDD/jitterentropy-library.git

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

if [ "$(cat mbedtls/.ludport-version 2>/dev/null || true)" != "$MBEDTLS_VERSION" ]; then
  rm -rf mbedtls mbedtls.tar.bz2.part
  curl -fsSL --retry 3 -o mbedtls.tar.bz2.part "$MBEDTLS_URL"
  got=$(sha256 mbedtls.tar.bz2.part)
  if [ "$got" != "$MBEDTLS_SHA256" ]; then
    echo "Mbed TLS archive checksum mismatch: got $got, expected $MBEDTLS_SHA256" >&2
    rm -f mbedtls.tar.bz2.part
    exit 1
  fi
  mkdir mbedtls
  tar xjf mbedtls.tar.bz2.part -C mbedtls --strip-components=1
  rm -f mbedtls.tar.bz2.part
  echo "$MBEDTLS_VERSION" >mbedtls/.ludport-version
  echo "Mbed TLS $MBEDTLS_VERSION ready"
fi

if [ "$(cat jitterentropy/.ludport-version 2>/dev/null || true)" != "$JENT_COMMIT" ]; then
  rm -rf jitterentropy
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$JENT_TAG" "$JENT_URL" jitterentropy
  got=$(git -C jitterentropy rev-parse HEAD)
  if [ "$got" != "$JENT_COMMIT" ]; then
    echo "jitterentropy $JENT_TAG is commit $got, expected $JENT_COMMIT" >&2
    rm -rf jitterentropy
    exit 1
  fi
  rm -rf jitterentropy/.git
  echo "$JENT_COMMIT" >jitterentropy/.ludport-version
  echo "jitterentropy $JENT_TAG ready"
fi
