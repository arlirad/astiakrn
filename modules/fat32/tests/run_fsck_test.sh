#!/bin/sh
# Run the FAT VFS tool with the arena launcher, then verify the image it
# wrote with fsck.fat.  Any filesystem inconsistency fails the test.
set -eu

tool=$1
image=$2
variable=${3:-FAT_TEST_IMAGE}

env "$variable=$image" setarch -R "$tool"
fsck.fat -n "$image"
