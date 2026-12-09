# Xeneon Edge Driver

Headless Linux control for the **Corsair Xeneon Edge** (14.5", 2560x720
touchscreen strip): DDC/CI picture control and the panel's HID brightness,
served over a local socket and a small CLI.

This is a stripped-down fork of
[aabdelghani/corsair-xeneon-edge-linux](https://github.com/aabdelghani/corsair-xeneon-edge-linux)
(EdgeLine). It keeps only the hardware side that
[touchveil](https://github.com/Otzlotz/touchveil-ai) and similar tools need.
The Electron UI, the panel dashboard, packaging, telemetry, media and
notification watchers, per-app rules, the update checker and the X11/xinput
touch stack were removed.

GPL-3.0, like upstream. No kernel module, no root daemon.

## What is in here

```
agent/     C++17, Qt Core + Network, hidapi. edgeline-agent (daemon) and edgeline (CLI).
udev/      60-corsair-xeneon.rules: user access to the Bragi HID interface.
PROTOCOL.md  The Bragi control channel (1b1c:1d0d), what is verified.
docs/TOUCH.md  How touch works on Linux (kernel hid-multitouch, no driver needed).
```

### How the panel is reached

| What | Channel | Needs |
| --- | --- | --- |
| Touch | separate USB device `27c0:0859`, kernel `hid-multitouch` | nothing (works out of the box) |
| Brightness (iCUE's "Brightness") | Bragi HID `1b1c:1d0d`, hidraw | the udev rule below |
| Backlight, contrast, preset, RGB gain, input, power | DDC/CI via `ddcutil` (VCP 0x10, 0x12, ...) | `ddcutil`, `i2c-dev`, membership in the `i2c` group |

Touch itself is not handled here at all. Under Wayland/Hyprland, touchveil
reads the digitizer directly from evdev.

## Build

Dependencies (Debian/Ubuntu names): `cmake`, `pkg-config`, `qt6-base-dev`,
`libhidapi-dev`. At runtime: `ddcutil`.

```sh
cmake -S agent -B agent/build -DCMAKE_BUILD_TYPE=Release
cmake --build agent/build -j"$(nproc)"
(cd agent/build && ctest)
```

The binaries are `agent/build/edgeline-agent` and `agent/build/edgeline`.

## Setup, once

```sh
sudo cp udev/60-corsair-xeneon.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger
sudo modprobe i2c-dev                # make it permanent via /etc/modules-load.d/
sudo usermod -aG i2c "$USER"         # then log out and back in
```

## Use

Start the agent (as your user, e.g. from your compositor's autostart):

```sh
edgeline-agent &
```

Then:

```sh
edgeline status                    # panel and DDC state
edgeline set brightness 50         # HID brightness, 0..100
edgeline set backlight 40          # DDC VCP 0x10
edgeline get contrast
edgeline gain 90 95 100            # RGB gain (only under the "User" preset)
edgeline reset colour              # factory | brightness | colour
edgeline profile save night        # also: list, show, apply, delete, rename
edgeline list                      # identify the panel, check hidraw access (no agent)
edgeline probe                     # read-only HID reconnaissance (no agent)
```

Values are checked against the panel's real maximum first, so `set sharpness 9`
is refused with the actual limit instead of failing inside ddcutil.

### Talking to the agent from another program

One JSON object per line on `$XDG_RUNTIME_DIR/edgeline.sock`:

```
request   {"id":1,"method":"screen.set","params":{"field":"brightness","value":40}}
response  {"id":1,"result":{...}}   |   {"id":1,"error":"..."}
event     {"event":"screen","data":{...}}          (unsolicited)
```

```sh
edgeline methods                              # every method the agent answers
edgeline call state.all
edgeline call --compact ddc.set '{"code":16,"value":40}'
edgeline watch screen ddc                     # pushed events, one JSON line each
```

Events: `ddc`, `ddcLog`, `device`, `screen`, `profiles`.

| Method | What it does |
|---|---|
| `rpc.methods` | Lists every method name. |
| `system.info` | Version, config paths, ddcutil version, i2c bus, socket. |
| `state.all` | system, device, ddc and screen in one reply. |
| `device.state` | Whether the panel is present and its hidraw node accessible. |
| `screen.state` | Brightness, backlight and contrast as the panel reports them over HID. `refresh: true` re-reads. |
| `screen.set` (**writes**) | Sets `field` `brightness` to `value` 0..100 over HID. |
| `ddc.state` | Last known VCP values with their maxima, plus capabilities. |
| `ddc.get` | Queues a read of VCP `code`; the value arrives as a `ddc` event. |
| `ddc.set` (**writes**) | Queues a write of `value` to VCP `code`. **0x60 (input) can black out the panel, 0xD6 (power) can switch it off.** |
| `ddc.restoreDefaults` (**writes**) | **Panel reset by `scope`: `factory`, `brightness` or `color`.** |
| `profiles.list` / `profiles.get` | Saved picture profiles. |
| `profiles.save` / `apply` / `delete` / `rename` (**writes**) | Manage profiles (DDC picture values only). |
| `agent.quit` (**writes**) | Stops the agent. |

If you only need brightness and do not want a daemon, the raw HID exchange is
documented in [PROTOCOL.md](PROTOCOL.md), and `ddcutil setvcp 10 <n>` sets the
backlight directly.

## Credits

All of the hardware work is from upstream EdgeLine by aabdelghani. Protocol
facts there are re-implemented from open sources; the HID work cross-references
OpenRGB (GPL-2) and OpenLinkHub (GPL-3), which is why this project is GPL-3.0.
See [PROTOCOL.md](PROTOCOL.md).

Not affiliated with or endorsed by Corsair.
