#!/bin/sh
set -eu
mkdir -p build
gcc -std=gnu11 -O2 -fno-pie -no-pie -ffunction-sections -fdata-sections \
    -Wall -Wextra -Werror -Wl,--gc-sections tests/devices.c -o build/check-devices
build/check-devices
echo 'Devices passed CP437, DMI, ACPI S5, bounds, timer wrap and 24000 malformed input cases.'
