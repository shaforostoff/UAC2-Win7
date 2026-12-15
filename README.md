# UAC2-Win7

An ASIO driver that plays to USB Audio Class 2 (UAC2) devices on Windows 7, which has no UAC2
driver of its own. It runs in user mode on top of [libusbK](https://github.com/mcuee/libusbk):
no kernel driver of ours, no test signing, no virtual audio cable. Any ASIO host can use it; this
guide sets it up for foobar2000.

Tested with a FiiO KA11 in UAC2 mode on a MacBook Air (2014) running Windows 7 SP1 x64, through
foobar2000 1.5 with its ASIO component.

## What works

- Playback, 2 channels (or as many as the device has), 16/24/32-bit, every rate the device's
  clock reports (44.1 to 384 kHz on the KA11). The driver picks the deepest format the device has.
- Devices with asynchronous playback and an explicit feedback endpoint. This is how most USB DACs
  and headphone dongles work.
- High-speed (USB 2.0) devices, on 32- and 64-bit Windows 7 and later. Full-speed devices are
  handled too, but none has been tested yet.
- Recovery on its own: if the device glitches or is unplugged and plugged back in within 30 s, the
  driver brings the stream back without the player noticing. It needs no admin rights to do so.

Not yet:

- Recording (inputs).
- Devices that use implicit feedback (they time playback from their recording stream), such as
  the M-Audio AIR 192|8. The driver refuses to start on them and says why.
- More than one device at a time: the driver opens the first UAC2 device bound to libusbK.

The driver favours reliability over latency: about 150 ms in total at 44.1 kHz with the default
1024-frame buffers. That suits playback, and players such as foobar2000 compensate for it, but it
is too much for live monitoring.

## Setting it up for foobar2000 on Windows 7

You need administrator rights for steps 2 and 3, once.

### 1. Put the device in UAC2 mode

Some devices start in UAC1 mode, which Windows 7 plays to with its own driver. If yours does,
switch it to UAC2 (on the KA11, as its manual describes). In Device Manager a UAC2 device then
shows up without a driver, usually under "Other devices".

### 2. Bind the device's audio interface to libusbK with Zadig

1. Download [Zadig](https://zadig.akeo.ie/) and run it.
2. Choose **Options → List All Devices**.
3. In the list, pick your device's **audio** interface. A composite device lists one entry per
   interface, for example "FIIO KA11 (Interface 0)" and "FIIO KA11 (Interface 1)":
   - Pick the one with no driver (Zadig shows "(NONE)" as its current driver), not the one already
     on **HidUsb** or another Windows driver. On the KA11 it is **Interface 1**.
   - If you are not sure, `uac2probe hub` (below) shows which interfaces hold the audio function.
4. Choose **libusbK** as the target driver and click **Install Driver** (or **Replace Driver**).

Zadig also puts `libusbK.dll` into `C:\Windows\System32` (and `SysWOW64`), where the ASIO driver
finds it. Leave any HID interface (volume buttons) on its Windows driver.

### 3. Install the ASIO driver

Copy the driver files to a folder that stays put, for example `C:\Program Files\UAC2-Win7`:

- `asiouac2.dll`, the 32-bit driver, for 32-bit players such as foobar2000 1.x;
- `asiouac264.dll`, the 64-bit driver, for 64-bit players.

Then register them from a command prompt run as administrator:

```bat
cd "C:\Program Files\UAC2-Win7"
%windir%\SysWOW64\regsvr32 asiouac2.dll
%windir%\System32\regsvr32 asiouac264.dll
```

On 32-bit Windows, register `asiouac2.dll` with `%windir%\System32\regsvr32` and skip the 64-bit
one. Either way, both appear to ASIO hosts as **ASIO USB Audio Class 2 Driver**.

To remove the driver, run the same commands with `/u` before the file name, then delete the files.

### 4. Set up foobar2000

1. foobar2000 1.x needs its ASIO output component, `foo_out_asio`, from the foobar2000
   components page. Install it through **Preferences → Components → Install…** and restart
   foobar2000.
2. In **Preferences → Playback → Output**, choose **ASIO : ASIO USB Audio Class 2 Driver** as the
   device.
3. Play something. The device switches to each track's sample rate by itself.

Keep foobar2000's volume at 0 dB for bit-perfect output, and set the level on the device or the
amplifier instead.

If the device is not listed, restart foobar2000 after registering the driver. If it is listed but
nothing plays, see the next section.

## When something goes wrong

The driver writes what it does to `%TEMP%\asiouac2.log` (for example
`C:\Users\<you>\AppData\Local\Temp\asiouac2.log`):

- the device and format it opened;
- every start, stop and rate change;
- a line every 10 s with underruns, USB errors and the device's clock rate;
- each recovery step after a glitch or an unplug.

Common causes:

| Log says | What to do |
| --- | --- |
| no UAC2 device … is bound to libusbK | Step 2: the audio interface is not on libusbK, or the device is unplugged. |
| implicit feedback | The device is not supported yet (see above). |
| the format changed, or came back with another format | The device was switched to another mode while playing: stop and start playback. |

The driver's control panel (foobar2000: **Preferences → Playback → Output → ASIO →** the driver,
then **Configure**) shows the device, the format and the counts so far.

### Tools

These are command-line tools for checking a device without a player. Each needs `libusbK.dll`
(installed by Zadig, or next to the exe).

- **`uac2probe hub [VID:PID]`** reads a device's descriptors through the USB hub, whatever its
  driver, and shows its audio functions, interfaces, formats and rates. Run it before Zadig, to
  see which interface to bind. `uac2probe usb` asks the device's clock (needs libusbK).
- **`uac2play [VID:PID] [--rate HZ] [--seconds N]`** plays a test tone straight through libusbK,
  without ASIO, and prints the stream's state every second. `uac2play --help` lists all its
  options.
- **`asiotest [--rate HZ] [--buffer FRAMES] [--seconds N]`** loads the ASIO driver from its own
  folder, without registering it, and plays a tone through it.

## Building

You need:

- Visual Studio 2022 (the v143 toolset) with the Windows 10/11 SDK. The binaries still run on
  Windows 7: they target it and link the C runtime statically.
- The [Steinberg ASIO SDK](https://www.steinberg.net/developers/) 2.3, unpacked into `ASIO SDK`
  (so that `ASIO SDK\common\asio.h` exists). Its licence does not allow redistributing it, so it
  is not in this repository.
- libusbK's development kit, which is in `libusbK-dev-kit`.

Build from a Developer Command Prompt, for each platform (`Win32` and `x64`):

```bat
msbuild uaclib\uaclib.vcxproj -p:Configuration=Release -p:Platform=Win32 -p:PlatformToolset=v143 -p:WindowsTargetPlatformVersion=10.0
msbuild Driver\asiouac2.vcxproj -p:Configuration=Release -p:Platform=Win32 -p:PlatformToolset=v143 -p:WindowsTargetPlatformVersion=10.0
msbuild uac2probe\uac2probe.vcxproj -p:Configuration=Release -p:Platform=Win32
msbuild uac2play\uac2play.vcxproj -p:Configuration=Release -p:Platform=Win32
msbuild asiotest\asiotest.vcxproj -p:Configuration=Release -p:Platform=Win32
```

The driver ends up in `Driver\Release\bin\asiouac2.dll` (Win32) and
`Driver\Release\bin64\asiouac264.dll` (x64). The older projects still name the Visual Studio
2012 toolset, hence the overrides.

## Layout

| Folder | What it is |
| --- | --- |
| `uaclib` | The UAC2 library: descriptor parser, libusbK device access, the playback stream engine, the ring buffer. |
| `Driver` | The ASIO driver. |
| `uac2probe`, `uac2play`, `asiotest` | The tools above. |
| `testdata` | Descriptor dumps of tested devices, used by the parser's tests. |
| `WidgetTest`, `WidgetControl`, `dump2wav`, `Installer`, `DriverPackages` | Left from Win-Widget, not yet updated for UAC2-Win7. |

## History and licence

This project is a fork of [Win-Widget](http://code.google.com/p/sdr-widget/), the Windows
software for the Audio-Widget and SDR-Widget by Nikolay Kovbasa and others, whose ASIO driver it
started from. It is under the BSD licence; see `LICENSE-bsd.txt`.
