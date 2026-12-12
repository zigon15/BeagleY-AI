#!/bin/sh
set -eu
cd "$(dirname -- "$0")"
mkdir -p build/netboot
exec tio -b 1000000 -d 8 -s 1 -p none -f none -L --log-file build/netboot/uart.log --log-strip /dev/ttyUSB0
