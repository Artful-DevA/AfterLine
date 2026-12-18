AfterLine records your meetings on Linux, Windows and Mac and writes a full transcript and clear notes, privately, on your own
computer.

**Which file do I download?**

| Your system | File |
|---|---|
| Ubuntu 26.04 / 24.04 / 22.04, Pop!_OS, Zorin OS | `afterline_*_ubuntu-<release>_amd64.deb` |
| Linux Mint 22 / 21 | the Ubuntu 24.04 / 22.04 `.deb` |
| Debian 13 / 12 | `afterline_*_debian-<release>_amd64.deb` |
| Fedora 44 / 43 | `afterline-*-fedora-<release>.x86_64.rpm` |
| Arch Linux, EndeavourOS, Manjaro | `afterline-*-x86_64.pkg.tar.zst` |
| Other distributions | `AfterLine-*-x86_64.AppImage` |
| Windows 10 (2004 or newer) / 11, 64-bit | `AfterLine-*-Setup.exe` |
| Mac with an Apple chip (M1 or newer), macOS 15 or newer | `AfterLine-*-mac.dmg` |

On Linux, open the file with your software installer.

**Windows:** the installer isn't signed yet, so Windows may show "Windows protected your PC". Click **More info**,
then **Run anyway**.

**Mac:** the app isn't notarized by Apple yet, so the first time it won't open. Click **Done**, then go to System
Settings → Privacy & Security, scroll down and click **Open Anyway**. The DMG has a "How to open AfterLine" file with
every step. The Windows and Mac versions are new: please report anything that doesn't work.

On first launch AfterLine offers to download its speech model (190 MB)
and, optionally, its notes model (2.5 GB); after that it works offline.

On Linux, AfterLine requires PipeWire as the sound server (default everywhere except Ubuntu 22.04 and Linux Mint 21, where AfterLine
explains how to switch). Verify downloads with `sha256sum -c SHA256SUMS --ignore-missing`.

What changed: see [CHANGELOG.md](https://github.com/Artful-DevA/AfterLine/blob/main/CHANGELOG.md). Known
limitations: see the README.
