#!/bin/sh
set -eu
cd "$(dirname -- "$0")"
mkdir -p build/netboot
exec tio -b 115200 -f none -L --log-file build/netboot/uart.log --log-strip /dev/ttyUSB0
