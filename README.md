# UAC2-Win7

An ASIO driver that plays to USB Audio Class 2 (UAC2) devices on Windows 7, which has no UAC2
driver of its own. It runs in user mode on top of [libusbK](https://github.com/mcuee/libusbk):
no special kernel driver needed. Any ASIO host can use it; this guide sets it up for foobar2000.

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

You need administrator rights for step 2, once.

### 1. Put the device in UAC2 mode

Some devices start in UAC1 mode, which Windows 7 plays to with its own driver. If yours does,
switch it to UAC2 (on the KA11, as its manual describes). In Device Manager a UAC2 device then
shows up without a driver, usually under "Other devices".

### 2. Run the installer

Plug the device in, then run `UAC2-Win7-<version>-setup.exe`. It:

- installs the ASIO driver for 32-bit players and, on 64-bit Windows, for 64-bit players too;
- with **Bind connected UAC2 devices to libusbK** ticked, gives the audio interface of every
  connected UAC2 device that has no working driver yet the libusbK driver, which the ASIO driver
  talks to. "No working driver" means none at all, or Windows' USB Audio Class 1 driver
  (`usbaudio`), which Windows 7 sometimes matches to a UAC2 device but cannot start it with
  (Device Manager shows code 10). Other interfaces, such as volume buttons or MIDI, keep their
  Windows drivers, and devices on a vendor's driver are left alone.

The binding step is `uac2bind`, built on [libwdi](https://github.com/pbatard/libwdi), the library
inside Zadig. Like Zadig, it signs the driver package with a certificate it creates on this PC,
and adds that certificate to the PC's trusted root and trusted publisher stores. The certificate's
private key is deleted as soon as the package is signed, so it cannot sign anything else.

A device plugged in later, or one that was not in UAC2 mode, can be bound from the Start menu:
**UAC2-Win7 → Bind a UAC2 device to libusbK**.

### Without the installer

The same can be done by hand.

1. Bind the device's audio interface to libusbK with [Zadig](https://zadig.akeo.ie/):
   - Choose **Options → List All Devices**.
   - Pick your device's **audio** interface. A composite device lists one entry per interface,
     for example "FIIO KA11 (Interface 0)" and "FIIO KA11 (Interface 1)". Pick the one with no
     driver (Zadig shows "(NONE)"), not the one on **HidUsb** or another Windows driver. On the
     KA11 it is **Interface 1**. `uac2probe hub` (below) shows which interfaces hold the audio
     function.
   - Choose **libusbK** as the target driver and click **Install Driver**.

   Zadig also puts `libusbK.dll` into `C:\Windows\System32` (and `SysWOW64`), where the ASIO
   driver finds it.
2. Copy `asiouac2.dll` (32-bit) and `asiouac264.dll` (64-bit) to a folder that stays put, and
   register them from a command prompt run as administrator:

   ```bat
   %windir%\SysWOW64\regsvr32 asiouac2.dll
   %windir%\System32\regsvr32 asiouac264.dll
   ```

   On 32-bit Windows, register `asiouac2.dll` with `%windir%\System32\regsvr32` and skip the
   64-bit one. To remove them, run the same commands with `/u` before the file name.

### 3. Set up foobar2000

1. foobar2000 1.x needs its ASIO output component, `foo_out_asio`, from the foobar2000
   components page. Install it through **Preferences → Components → Install…** and restart
   foobar2000.
2. In **Preferences → Playback → Output**, choose **ASIO : ASIO USB Audio Class 2 Driver** as the
   device.
3. Play something. The device switches to each track's sample rate by itself.
   Some devices run at a single rate (the HeadRush Flex Prime only at 48 kHz, for example: the
   driver's control panel lists the rates). For those, add **Resampler (SoX)** in
   **Preferences → Playback → DSP Manager** and set it to that rate, or tracks at other rates
   will not play.

Keep foobar2000's volume at 0 dB for bit-perfect output, and set the level on the device or the
amplifier instead.

If the device is not listed, restart foobar2000 after installing the driver. If it is listed but
nothing plays, see the next section.

### Removing it

Uninstall **UAC2-Win7** from **Control Panel → Programs and Features**. That removes the ASIO
driver and the tools. It leaves the devices on libusbK and the certificates in place, since other
software may use them too. To undo those as well:

- In Device Manager, right-click the device's audio interface (under **libusbK USB Devices**),
  choose **Uninstall**, and tick **Delete the driver software for this device**.
- In `certmgr.msc` (run as administrator, **Local Computer**), delete the certificates named
  `USB\VID_…&PID_…&MI_… (libwdi autogenerated)` from **Trusted Root Certification Authorities**
  and **Trusted Publishers**.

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

The installer puts these command-line tools in its `tools` folder. Each needs `libusbK.dll`
(installed by Zadig, or next to the exe).

- **`uac2probe hub [VID:PID]`** reads a device's descriptors through the USB hub, whatever its
  driver, and shows its audio functions, interfaces, formats and rates. Run it before Zadig, to
  see which interface to bind. `uac2probe usb` asks the device's clock (needs libusbK).
- **`uac2bind list`** shows the UAC2 audio functions and their drivers; **`uac2bind install`**
  binds those with no working driver (run as administrator; `--force` also replaces any other
  driver). The installer and its Start menu shortcut
  use it.
- **`uac2play [VID:PID] [--rate HZ] [--seconds N]`** plays a test tone straight through libusbK,
  without ASIO, and prints the stream's state every second. `uac2play --help` lists all its
  options.

Building from source (below) also gives **`asiotest [--rate HZ] [--buffer FRAMES] [--seconds N]`**,
which the installer leaves out. It loads the ASIO driver from its own folder, where the build puts
it, without registering it, and plays a tone through it.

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

To build the installer, also install [Inno Setup 6](https://jrsoftware.org/isinfo.php) and Git,
then run:

```bat
powershell -ExecutionPolicy Bypass -File Installer\build.ps1 -Version 0.3.0
```

It downloads libwdi 1.5.1 and checks its SHA-256, applies `Installer\libwdi\libwdi-1.5.1.patch`
(see `Installer\libwdi\README.md`), builds everything above plus `uac2bind`, and writes
`Installer\Output\UAC2-Win7-<version>-setup.exe`.

## Layout

| Folder | What it is |
| --- | --- |
| `uaclib` | The UAC2 library: descriptor parser, libusbK device access, the playback stream engine, the ring buffer. |
| `Driver` | The ASIO driver. |
| `uac2probe`, `uac2play`, `uac2bind`, `asiotest` | The tools above. |
| `Installer` | The installer: `build.ps1`, the Inno Setup script and the libwdi patch. |
| `testdata` | Descriptor dumps of tested devices, used by the parser's tests. |
| `DriverPackages` | The libusbK 3.0.7 driver files, which the installer embeds. |
| `WidgetTest`, `WidgetControl`, `dump2wav` | Left from Win-Widget, not yet updated for UAC2-Win7. |

## History and licence

This project is a fork of [Win-Widget](http://code.google.com/p/sdr-widget/), the Windows
software for the Audio-Widget and SDR-Widget by Nikolay Kovbasa and others, whose ASIO driver it
started from. It is under the BSD licence; see `LICENSE-bsd.txt`. `uac2bind` links libwdi,
which is under the LGPL v3, and the installer ships libusbK 3.0.7; their licences are in the
installer's `licences` folder.
