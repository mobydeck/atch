#!/bin/sh -ex

rm -rf ./build
mkdir -p ./build

# -B: always compile. On a shared folder (Docker on macOS) the container can still
# see object files the host has just deleted, and make would skip building them.
BUILDDIR=./build make -B
strip -s ./build/atch
# Otherwise, make on the host would try to link them.
rm -f ./*.o
