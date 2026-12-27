#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 The Chamesle Project
# builds mag for Noel with clang and lld, on c.h:
#   ./build.sh          mag for amd64          ./build.sh i386    mag for i386 (the T60)
#   ./build.sh efi      BOOTX64.EFI and BOOTIA32.EFI, mag-boot (mag.c -DMAG_EFI)
#   ./build.sh bios     mag-boot.mbr, a disk's first sector, and mag-boot.bios, its freebsd-boot partition
set -e
cd "$(dirname "$0")"
CC=${CC:-clang}
if [ "$1" = efi ]; then
    # clang looks for lld-link on its path; packages call it lld-link19
    t=$(mktemp -d); trap 'rm -rf $t' EXIT
    l=$(command -v lld-link || ls /usr/local/bin/lld-link* 2>/dev/null | tail -1)
    [ -n "$l" ] && ln -s "$l" $t/lld-link; PATH=$t:$PATH
    for a in x86_64:BOOTX64 i686:BOOTIA32; do
        $CC --target=${a%%:*}-unknown-windows -DMAG_EFI -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter \
            -ffreestanding -fno-builtin -fno-stack-protector -fshort-wchar -mno-red-zone -mno-stack-arg-probe \
            -nostdlib -fuse-ld=lld -Wl,-entry:efi_main -Wl,-subsystem:efi_application -o ${a##*:}.EFI mag.c
    done
    exit
fi
if [ "$1" = bios ]; then
    t=$(mktemp -d); trap 'rm -rf $t' EXIT
    cat >$t/ld <<'X'
SECTIONS {
    .mbr 0x600 : AT(0) { *(.mbr) }
    .start 0x7c00 : AT(0x200) { *(.start) *(.text*) *(.rodata*) *(.data*) }
    .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) __bss_end = .; }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
ASSERT(__bss_end < 0x5f000, "mag-boot does not fit under its stack")
ASSERT(SIZEOF(.mbr) <= 440, "the first sector is full")
X
    $CC --target=i686-unknown-none-elf -DMAG_BIOS -std=gnu11 -Os -Wall -Wextra -Wno-unused-parameter -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast \
        -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-asynchronous-unwind-tables -mno-sse -mno-mmx -mno-80387 -msoft-float -c -o $t/o mag.c
    ld.lld -T $t/ld -e start16 -o $t/e $t/o
    objcopy -O binary -j .mbr $t/e mag-boot.mbr; objcopy -O binary -j .start $t/e mag-boot.bios
    truncate -s 510 mag-boot.mbr; printf '\125\252' >>mag-boot.mbr
    exit
fi
arch=x86_64
[ "$1" = i386 ] && arch=i386 M32=-msse2
$CC --target=$arch-unknown-freebsd15.0 $M32 -std=gnu11 -O2 -Wall -Wextra -Wno-missing-field-initializers -Wno-deprecated-non-prototype \
    -Wno-unused-parameter -Wno-empty-body -static -nostdlib -ffreestanding -fno-builtin -fno-stack-protector \
    -fno-asynchronous-unwind-tables -fno-pie -ffunction-sections -fdata-sections -fuse-ld=lld -Wl,--gc-sections -Wl,-s \
    -Wl,-z,norelro -o mag mag.c
