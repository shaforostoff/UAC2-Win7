# libwdi in UAC2-Win7

`uac2bind` links [libwdi](https://github.com/pbatard/libwdi) 1.5.1, the library inside Zadig,
to install libusbK for UAC2 devices. libwdi is under the GNU LGPL v3 (`COPYING-LGPL`, which
builds on the GPL v3 in `COPYING`).

`Installer\build.ps1` downloads the libwdi 1.5.1 source from
<https://codeload.github.com/pbatard/libwdi/zip/refs/tags/v1.5.1>, checks its SHA-256
(`746547aaf927cae44c75512d763941805928427f4ba4df3dbb40c3f7f561821e`), and applies
`libwdi-1.5.1.patch` before building it. The patch:

- builds for libusbK only: no WinUSB (so no WDK) and no libusb-win32;
- embeds the libusbK 3.0.7 driver files from `DriverPackages`, which build.ps1 lays out in
  `Installer\build\libusbK-3.0.7`: `libusbK.sys` and `libusbK.dll`, x86 and amd64;
- leaves out the KMDF 1.9 co-installer that libusbK comes with, from the embedded files, the INF
  and the catalog. Windows 7 and later include KMDF 1.9, all libusbK 3.0.7 needs (WDF_VER 1009
  still sets the INF's KMDF version), and the two co-installers were 3 MB of the 6 MB installer;
- leaves out `libusb0.dll` the same way: the driver and tools use libusbK's own API, not
  libusb-win32's;
- runs the embedder as `.\embedder`, so the build step does not depend on Windows searching the
  current folder for programs;
- drops the ARM64 helper, so no ARM64 build tools are needed.

To rebuild `uac2bind` with another libwdi, change the version and hash in build.ps1 and remake
the patch against that version.
