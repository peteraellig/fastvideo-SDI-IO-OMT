# FastVideo SDI-IO-OMT

**[Download the Windows x64 installer · 2.2.0.0](https://github.com/peteraellig/fastvideo-SDI-IO-OMT/releases/download/v2.2.0.0/FastVideo-IO-SDI-OMT-Setup-2.2.0.0.exe)** · [macOS version](https://github.com/peteraellig/fastvideo-SDI-IO-OMT-macos) · [Release notes](CHANGELOG.md) · [0BSD license](LICENSE)

Convert multiple channels between Blackmagic SDI, OMT and NDI. Each port keeps its own column, with outputs above inputs. Check the signal with live previews and audio meters, or open **LANshare** to watch feeds in a browser on your local network.

![DeckLink Duo 2 with two running outputs, one running input and LANshare enabled](IO.png)

This is the successor to [SDI Converter 2](https://github.com/peteraellig/SDI_converter2). The installer and window title use **FastVideo IO-SDI-OMT**. Setup replaces the previous executable and keeps your channel settings.

## Getting started

1. Install Blackmagic Desktop Video and configure the card in Desktop Video Setup. For NDI, install [NDI Tools](https://ndi.video/tools/).
2. Run the installer above. It includes .NET and the Visual C++ runtime. The interface also requires WebView2.
3. On a stopped port, choose **IN** to send SDI to the network or **OUT** to receive a network source. Set the network name or source, select the audio channels and click **Start**. Use **Start all** and **Stop all** to control the ports together.
4. For browser viewing, enable **LANshare** and open the displayed address on a phone, tablet or computer on the same trusted network.

## Port controls

- **IN / OUT:** one button per port. A port that changes its side moves to the other container and keeps its column. Only directions the
  driver offers can be chosen, and only while the port is stopped.
- **Output:** choose the OMT or NDI source from the list. Refresh searches the network again. A source that is not in the list can be typed in the settings of the port.
- **Input:** type the name in the network and choose OMT, NDI or both. The video format is always the one of the SDI signal; there is no format conversion.
- **Audio:** a group of four channels (1-4, 5-8, 9-12, 13-16), 8 or 16 channels, a stereo pair, one channel, or off. An input sends the chosen SDI channels.
  An output puts the first channels of the source on the chosen SDI channels; channels the source does not have stay silent.
- **Live pictures** show what runs through each port, about five per second, only while the window is visible. The bar at the right edge is the audio level.
- **Audio meters** opens a small floating window with the level of every channel: on an input all channels of the SDI signal, on an output all channels of the source.
  The channels that go on have a white number. Sound on channels that are not sent is pointed out. Only running ports are measured.
- **LANshare** shows the OMT and NDI sources of the network in the browser of an iPad, phone or computer, also the running SDI inputs, which keep
  sending as OMT or NDI. The button opens its window: switch, address for the iPad, firewall and settings. It runs as a process of its own beside the ports
  and needs an NVIDIA graphics card or Intel Quick Sync. ○ off, ● on with the number of viewers, ⊘ not possible on this computer, ⚠ firewall not open yet.
- **Update:** a newer version is announced at the start in a window of its own and with a button above the ports.
- **Grey port:** another program uses it. It can be operated again as soon as it is free.
- **Warnings:** a triangle at the port and a word in the status. A click on the triangle shows the reason in the log. Yellow = the port runs but something is missing, red = it stopped.
- **Settings** of each port: buffer, OMT quality, what happens when a name exists, NDI level, restart, start with the program, figures, log.
- LANshare has the same settings as the separately installed FastVideo OMT LANshare (`%LOCALAPPDATA%\FastVideoBrowser2`); only one of the two can be on.
- Ports used or released by other programs are noticed by themselves (every 3 seconds).

Settings are saved with every change in `%APPDATA%\SDI Converter 2\channels.json`. The driver's persistent identities track ports across
enumeration changes; older devices fall back to indices, so verify assignments after hardware changes.
Desktop Video Setup controls which sub-devices and connectors exist; the program does not change card profiles.

## Processing capacity

Displays system CPU/RAM, combined channel CPU/RAM, and per-channel CPU/RAM. CPU uses total machine capacity.
A single saturated core or network bottleneck can cause frame loss even with low overall CPU.
System CPU at least 85% for five samples generates an advisory, not a benchmark or automatic stream limit.
Frame/audio loss and late/dropped output frames are visible. Port count does not predict sustainable streams.

Each port runs in a separate C++ engine process. Approximate latency is 20 ms from SDI to OMT and 40–60 ms from OMT to SDI. Actual timing depends on hardware and buffer settings.

## Build from source

Use Windows x64, Visual Studio 2026 with the C++ desktop workload (MSVC, ATL, Windows SDK and CMake), the .NET 10 SDK and Blackmagic Desktop Video.

The full build includes [LANshare 0.1.0.26](components/OMT-Lanshare) and the [update helper](components/fastvideo_updater). Install Go 1.27 on PATH. Extract [LANshare's build dependencies](https://github.com/peteraellig/fastvideo-SDI-IO-OMT/releases/download/v2.2.0.0/LANshare-0.1.0.26-vendor.zip) into `components\OMT-Lanshare` so that it contains `vendor\ffmpeg`, `vendor\omt` and `vendor\opus`. Run these commands in PowerShell from the repository root.

```powershell
Push-Location components\OMT-Lanshare\server
go mod download all
Pop-Location
Push-Location components\fastvideo_updater
go mod download all
Pop-Location
.\components\OMT-Lanshare\Build.ps1
.\scripts\build-app.ps1
```

Run `app\fastvideo-io-sdi-omt.exe` with its accompanying files. To build the installer, use Inno Setup 6 or 7 and run `installer\build-setup.ps1`. For a converter-only build without Go or prebuilt LANshare, run just `scripts\build-app.ps1`.

## Validation

`scripts\test-channels.ps1` builds a simulated engine and runs two groups of checks at the same time in
`%LOCALAPPDATA%\sdi_converter2\channel-tests`: the channel logic, and the real window operated by script (with pictures in `evidence`).
Run `ChannelHarness.exe` without arguments to try the window with simulated ports.
Never copy the simulated engine into the production build or `app` folder.

## License

Original code is released under [0BSD](LICENSE). See [third-party notices](THIRD-PARTY-NOTICES.md). OMT retains its MIT license.
NDI is a registered trademark of Vizrt NDI AB.

Written by Peter Aellig and Claude (Anthropic).
