#!/usr/bin/env bash
set -eu
exec make -C "$(dirname "$0")" clean
