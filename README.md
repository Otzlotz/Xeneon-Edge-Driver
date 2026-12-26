# Xeneon Edge Driver

Linux driver that makes the **Corsair Xeneon Edge** (14.5", 2560x720
touchscreen strip) a set of ordinary devices. No daemon, no Qt, no own API.

| Part | Appears as | Provided by |
| --- | --- | --- |
| Picture | normal DRM output (`DP-*`, `HDMI-*`) | the kernel, nothing to install |
| Touch, multi-touch | normal touchscreen, `/dev/input/event*` | the kernel (`hid-multitouch`) |
| Backlight | `/sys/class/backlight/xeneon_edge` | **this driver** |
| Contrast, iCUE's "Brightness" | attributes of the HID device | **this driver** |
| Stable name for touch | `/dev/input/xeneon-edge-touch` | **the udev rule here** |

> **Status:** tested in a VM against an emulated panel (kernels 6.8 and 7.0),
> not yet on the real device. The backlight command comes from upstream's
> protocol notes; upstream itself set the backlight over DDC/CI instead.

## Install

You need `dkms`, `make`, a compiler and the headers of your kernel. DKMS
rebuilds the module after kernel updates.

```sh
sudo make install      # sudo make uninstall removes everything again
```

With Secure Boot on, the module only loads if your DKMS signing key is
enrolled (`mokutil`).

To try it without installing (until the next reboot):

```sh
make && sudo insmod hid-xeneon-edge.ko
```

## Use

```sh
brightnessctl -d xeneon_edge set 40%
brightnessctl -d xeneon_edge get
```

Always name the device with `-d`: on a laptop, brightnessctl may otherwise pick
the internal screen.

The other two settings take 0 to 100. Writing needs root or the `video` group:

```sh
cd /sys/bus/hid/drivers/xeneon-edge/0003:1B1C:1D0D.*/
cat contrast
echo 50 > panel_brightness     # what iCUE calls "Brightness"
```

Colour, input source and power are standard DDC/CI and work with `ddcutil`,
for example `ddcutil setvcp 14 0x05` for 6500 K.

### Touch on the right screen

If touches land on another monitor, bind the touchscreen in the compositor. In
Hyprland (Lua config, names from `hyprctl monitors`):

```lua
hl.config({ input = { touchdevice = { output = "DP-2" } } })
```

The panel has two event nodes called `wch.cn TouchScreen`. Programs that read
evdev directly should open `/dev/input/xeneon-edge-touch`, which is always the
multi-touch one. Details are in [docs/TOUCH.md](docs/TOUCH.md).

## Behaviour worth knowing

- `actual_brightness` is read from the panel, so it includes changes made in
  the on-screen menu. `brightness` is the last value written.
- `bl_power` has no effect. Switch the output off in the compositor instead.
- The hidraw node stays available for other tools.

## Test

```sh
tests/run-vm.sh [kernel version]
```

This boots the kernel in QEMU, emulates the control channel and the touch
controller through uhid, and checks the driver and the udev rule. The required
packages are listed at the top of the script.

## Credits and license

The protocol was worked out by
[EdgeLine](https://github.com/aabdelghani/corsair-xeneon-edge-linux) by
aabdelghani, of which this is a fork; see [PROTOCOL.md](PROTOCOL.md). The
repository is GPL-3.0. The driver and its tests are newly written and
GPL-2.0-or-later, so that the module can be combined with the kernel.

Not affiliated with or endorsed by Corsair.
