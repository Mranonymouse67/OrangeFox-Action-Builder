#!/bin/sh
# Every state of an update, with stand-ins for Android. Needs g++.
set -e
cd "$(dirname "$0")"; t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
g++ -std=c++17 -Wall -Wextra -Werror -DAB_OTA_UPDATER test.cpp -o "$t/test" && "$t/test"
