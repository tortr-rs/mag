#!/bin/sh
# builds mag for Noel with clang and lld, on c.h:
#   ./build.sh          mag for amd64          ./build.sh i386    mag for i386 (the T60)
#   ./build.sh efi      BOOTX64.EFI and BOOTIA32.EFI, mag-boot (mag.c -DMAG_EFI)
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
arch=x86_64
[ "$1" = i386 ] && arch=i386 M32=-msse2
$CC --target=$arch-unknown-freebsd15.0 $M32 -std=gnu11 -O2 -Wall -Wextra -Wno-missing-field-initializers -Wno-deprecated-non-prototype \
    -Wno-unused-parameter -Wno-empty-body -static -nostdlib -ffreestanding -fno-builtin -fno-stack-protector \
    -fno-asynchronous-unwind-tables -fno-pie -ffunction-sections -fdata-sections -fuse-ld=lld -Wl,--gc-sections -Wl,-s \
    -Wl,-z,norelro -o mag mag.c
