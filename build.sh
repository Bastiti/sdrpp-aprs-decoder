#!/bin/bash
# Builds the offline decoder and the tests (the SDR++ module itself is built with CMake, see README).
set -e
cd "$(dirname "$0")"
mkdir -p build
CORE="core/afsk.cpp core/ax25.cpp core/aprs.cpp"
g++ -O2 -std=c++17 -Wall -Wextra -Icore cli/aprs_cli.cpp $CORE -o build/aprs_cli
g++ -O2 -std=c++17 -Wall -Wextra -Icore tests/test_aprs.cpp $CORE -o build/test_aprs
echo "built build/aprs_cli and build/test_aprs"
