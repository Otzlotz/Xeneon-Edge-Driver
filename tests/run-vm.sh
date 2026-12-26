#!/bin/bash
# Boots a kernel in QEMU, emulates the panel through uhid and checks the
# driver. Usage: tests/run-vm.sh [kernel version]
# Needs qemu-system-x86, busybox-static, udev, kmod, cpio, gcc and the image,
# modules and headers of that kernel. Set VMLINUZ for a different image path.
set -euo pipefail
KVER=${1:-$(uname -r)}
VMLINUZ=${VMLINUZ:-/boot/vmlinuz-$KVER}
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
root=$tmp/root
mkdir -p "$root"/{bin,sbin,usr/bin,proc,sys,dev,run,etc/udev/rules.d,lib/systemd,usr/lib/udev/rules.d}

mkdir "$tmp/build"
cp "$here"/../{hid-xeneon-edge.c,Kbuild,Makefile,dkms.conf} "$tmp/build"
make -s -C "$tmp/build" KVER="$KVER"

mods=$root/lib/modules/$KVER
mkdir -p "$mods/updates"
cp "$tmp/build/hid-xeneon-edge.ko" "$mods/updates"
cp /lib/modules/"$KVER"/modules.{builtin,builtin.modinfo,order} "$mods"
for m in uhid hid-generic hid-multitouch; do
	modprobe -S "$KVER" --show-depends "$m" | awk '$1 == "insmod" {print $2}'
done | sort -u | while read -r f; do
	install -D "$f" "$root$f"
	case $f in	# busybox modprobe reads only plain modules
	*.zst) zstd -dq --rm "$root$f" ;;
	*.xz) xz -d "$root$f" ;;
	*.gz) gzip -d "$root$f" ;;
	esac
done
depmod -b "$root" "$KVER"

add() { # copies a program and its libraries
	install -D "$(readlink -f "$1")" "$root$2"
	{ ldd "$1" || true; } | grep -o '/[^ ]*' | while read -r l; do
		[ -e "$root$l" ] || install -D "$(readlink -f "$l")" "$root$l"
	done
}
cp "$(command -v busybox)" "$root/bin/busybox"
add "$(command -v udevadm)" /usr/bin/udevadm
ln -s /usr/bin/udevadm "$root/lib/systemd/systemd-udevd"
cp /usr/lib/udev/rules.d/{50-udev-default,60-input-id,80-drivers}.rules "$root/usr/lib/udev/rules.d"
cp "$here/../udev/60-corsair-xeneon.rules" "$root/etc/udev/rules.d"
cp /etc/passwd /etc/group "$root/etc"
gcc -Wall -Wextra -static -o "$root/fake-panel" "$here/fake-panel.c"
install -m 755 "$here/guest-init.sh" "$root/init"
(cd "$root" && find . | cpio -o -H newc --quiet | gzip -1) > "$tmp/initrd"

timeout 90 qemu-system-x86_64 -m 1024 -smp 2 -nographic -no-reboot \
	-kernel "$VMLINUZ" -initrd "$tmp/initrd" \
	-append "console=ttyS0 quiet panic=-1" </dev/null | tr -d '\r' | tee "$tmp/log"
grep -q "RESULT failures=0" "$tmp/log"
