#!/bin/bash
# Builds EFI/BOOT/BOOTX64.EFI, or the test version with: ./build.sh test
# Needs zig (https://ziglang.org), on PATH or in the ZIG variable.
cd "$(dirname "$0")"
F="-target x86_64-windows-gnu -ffreestanding -fno-stack-protector -mno-stack-arg-probe -mno-red-zone -fno-sanitize=all -fshort-wchar -Os -Wall -Wextra -nostdlib"
if [ "$1" = test ]; then D=-DSELFTEST; O=selftest.efi; else D=; O=EFI/BOOT/BOOTX64.EFI; fi
"${ZIG:-zig}" cc $F $D enable-pxe.c -o "$O" -Wl,--subsystem,efi_application -Wl,-e,EfiMain && ls -la "$O"
