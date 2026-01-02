#!/bin/bash
set -e

IMAGES_DIR="images"
ALPINE_VERSION="3.18.0"
ARCH="x86_64"
ROOTFS_DIR="$IMAGES_DIR/alpine"

mkdir -p "$ROOTFS_DIR"

if [ -f "$IMAGES_DIR/alpine-minirootfs.tar.gz" ]; then
    echo "Alpine tarball already exists, skipping download."
else
    echo "Downloading Alpine Linux minirootfs..."
    # Using a reliable mirror
    wget "https://dl-cdn.alpinelinux.org/alpine/v3.18/releases/x86_64/alpine-minirootfs-3.18.0-x86_64.tar.gz" -O "$IMAGES_DIR/alpine-minirootfs.tar.gz"
fi

echo "Extracting rootfs to $ROOTFS_DIR..."
# Need to extract as root for proper permissions, or use fakeroot if available, but for now we extract as user and might need sudo later for running
# For this lab demo, extracting as user is safer for the "build" step. 
# The runtime will need to be run as root anyway to map UIDs if we were doing user namespaces properly, 
# but we are just using simple sudo which runs as root inside.
tar -xzf "$IMAGES_DIR/alpine-minirootfs.tar.gz" -C "$ROOTFS_DIR"

echo "Creating OverlayFS directories..."
mkdir -p "$IMAGES_DIR/upper"
mkdir -p "$IMAGES_DIR/work"
mkdir -p "$IMAGES_DIR/merged"

echo "Rootfs ready at $ROOTFS_DIR"
echo "OverlayFS dirs ready in $IMAGES_DIR"
