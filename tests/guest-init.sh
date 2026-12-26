#!/bin/busybox sh
# Runs as init inside the test VM started by run-vm.sh.
/bin/busybox --install -s /bin
export PATH=/bin:/usr/bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev
mkdir -p /run
fails=0
check() { # description, actual, expected
	if [ "$2" = "$3" ]; then echo "ok   $1"
	else echo "FAIL $1: got '$2', expected '$3'"; fails=$((fails + 1)); fi
}
settle() { sleep 1; udevadm settle; }

/lib/systemd/systemd-udevd --daemon
modprobe uhid
/fake-panel > /run/panel.log & panel=$!
settle; settle

bl=/sys/class/backlight/xeneon_edge
hid=$(echo /sys/bus/hid/devices/0003:1B1C:1D0D.*)
echo "kernel $(uname -r)"
if [ ! -d $bl ]; then
	dmesg | tail -n 20; cat /run/panel.log
	echo "RESULT no backlight device"; poweroff -f
fi
check "driver loaded and bound automatically" "$(basename "$(readlink $hid/driver)")" xeneon-edge
check "hidraw node still present" "$(ls $hid/hidraw | wc -l)" 1
check "initial brightness read from panel" "$(cat $bl/brightness)" 95
check "max_brightness" "$(cat $bl/max_brightness)" 100
echo 40 > $bl/brightness
check "backlight write sent" "$(tail -n1 /run/panel.log)" "SET 02 00 40 size=64"
check "backlight read back" "$(cat $bl/actual_brightness)" 40
check "contrast read" "$(cat $hid/contrast)" 51
check "panel_brightness read" "$(cat $hid/panel_brightness)" 50
echo 60 > $hid/contrast
check "contrast write sent" "$(tail -n1 /run/panel.log)" "SET 02 01 60 size=64"
echo 30 > $hid/panel_brightness
check "panel_brightness write sent" "$(tail -n1 /run/panel.log)" "SET 02 02 30 size=64"
check "contrast read back" "$(cat $hid/contrast)" 60
check "panel_brightness read back" "$(cat $hid/panel_brightness)" 30
echo 101 > $bl/brightness 2>/dev/null; check "backlight 101 rejected" $? 1
echo 101 > $hid/contrast 2>/dev/null; check "contrast 101 rejected" $? 1
check "group on backlight" "$(stat -c '%G %a' $bl/brightness)" "video 664"
check "group on contrast" "$(stat -c '%G %a' $hid/contrast)" "video 664"

touch=$(basename "$(readlink -f /dev/input/xeneon-edge-touch)")
check "touch link points to hid-multitouch" \
	"$(basename "$(readlink -f /sys/class/input/$touch/device/device/driver)")" hid-multitouch

kill -USR1 $panel; sleep 1
check "change in on-screen menu visible" "$(cat $bl/actual_brightness)" 77

i=0; pids=
while [ $i -lt 200 ]; do
	echo $((i % 100)) > $bl/brightness & pids="$pids $!"
	i=$((i + 1))
done
wait $pids
check "200 parallel writes arrive" "$(grep -c 'SET 02 00' /run/panel.log)" 201

modprobe -r hid-xeneon-edge
check "unload removes the backlight" "$(ls /sys/class/backlight | wc -l)" 0
modprobe hid-xeneon-edge; settle
check "reload brings it back" "$(cat $bl/max_brightness)" 100

kill -USR2 $panel; sleep 1
echo 10 > $bl/brightness 2>/dev/null; check "silent panel gives an error" $? 1
modprobe -r hid-xeneon-edge; modprobe hid-xeneon-edge; settle
check "silent panel still gets a backlight" "$(cat $bl/brightness)" 100
kill $panel; settle
check "unplug removes the backlight" "$(ls /sys/class/backlight | wc -l)" 0

check "no kernel warnings" "$(dmesg | grep -cE 'WARNING:|BUG:|Oops|Call Trace')" 0
dmesg | grep -iE 'xeneon|WARNING:|BUG:|Oops' | tail -n 20
echo "RESULT failures=$fails"
poweroff -f
