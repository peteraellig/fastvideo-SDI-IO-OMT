# FastVideo IO-SDI-OMT for Windows 2.2.0.11

**[Latest Windows release](https://github.com/peteraellig/fastvideo-SDI-IO-OMT/releases/latest)** · [macOS version](https://github.com/peteraellig/fastvideo-SDI-IO-OMT-macos) · [Release history](https://github.com/peteraellig/fastvideo-SDI-IO-OMT/releases) · [0BSD license](LICENSE)

Convert Blackmagic SDI to OMT and NDI, play network sources out over SDI, or connect one SDI port directly to another. Set a video standard for each output, route up to 16 audio channels and monitor network feeds in a browser with LANshare.

The number of channels and the available input and output directions depend on your Blackmagic cards, external devices and driver configuration. Each port keeps its own column, with outputs above and inputs below.

![DeckLink Quad 2 with eight SDI ports configured as three inputs and five outputs on Windows](docs/decklink-8.png)

*Eight-channel example on Windows — a DeckLink Quad 2 with three inputs and five outputs. SDI 1 feeds SDI 3, SDI 2 feeds SDI 4, and three network sources feed SDI 5–7.*

This is the successor to [SDI Converter 2](https://github.com/peteraellig/SDI_converter2). Setup replaces the previous executable and keeps your channel settings.

## Getting started

1. Install Blackmagic Desktop Video and configure the card in Desktop Video Setup. For NDI, install [NDI Tools](https://ndi.video/tools/).
2. Download the **Windows installer (.exe)** from the latest Windows release above and run it on Windows x64. It includes .NET and the Visual C++ runtime. The interface also requires WebView2.
3. On a stopped port, choose **IN** to send SDI to the network or **OUT** to receive a network source. Set the network name or source, select the audio channels and click **Start**. Use **Start all** and **Stop all** to control the ports together.
4. For browser viewing, enable **LANshare** and open the displayed address on a phone, tablet or computer on the same trusted network.

## Video routing and standards conversion

| Signal path | What you can do |
| --- | --- |
| SDI → OMT / NDI | Name the input and send OMT, NDI or both at once. Network streams keep the incoming SDI video format. |
| OMT / NDI → SDI | Pick a network source for each output. New sources appear automatically. Check the live picture and audio level at each port. |
| SDI → SDI | Select another SDI port as the source. The output reserves that input while running. The signal stays local. |

For **upconversion, downconversion or cross-conversion**, set **Output format** on the SDI output. For example, feed a 1080i50 switcher from a 720p50 source. The converter handles resolution, progressive and interlaced video, colour, 4:3 and 16:9 framing, and frame rates including 50, 59.94 and 60 Hz. Choose **As the source** to follow the incoming format. Conversion requires a Direct3D 11 GPU.

## Audio matrix, embedder and disembedder

Direct SDI routing passes up to 16 channels through unchanged by default. To change the routing, open **Audio matrix** and clear **Audio unchanged**. For an OMT or NDI source, select **Matrix** under Audio. Click intersections to swap, duplicate or mute channels while the port is running.

- **Swap language tracks.** Your feed carries English on 1/2 and German on 3/4. To put German first, route **3 → 1** and **4 → 2**, then **1 → 3** and **2 → 4** for English. Both stereo pairs keep their left and right channels.
- **Embed live commentary.** Put the commentator’s USB interface on SDI channels 1/2 and the original stereo mix on 3/4. You can use up to eight audio devices per output, including Dante Virtual Soundcard.
- **Disembed for monitoring.** Copy selected SDI input channels to headphones or an audio interface without changing the outgoing feed. On a direct SDI path, audio timing follows the video conversion. Adjust **Delay** to compensate for a display or audio device.
- **Check levels.** Open **Audio meters** to see individual channel levels and identify which channels are being forwarded.

## LANshare browser preview

Enable **LANshare** and open the displayed address on a phone, tablet or computer on the same network. Select an OMT or NDI source, including any SDI input that FastVideo IO is sending to the network.

**Direct SDI-to-SDI signals are unavailable in LANshare, including upconverted and downconverted signals.** A reserved SDI input cannot simultaneously send a network stream.

On Windows, LANshare requires an NVIDIA GPU or Intel Quick Sync. Its window shows the viewer count, firewall status and settings.

## Port controls

- **IN / OUT:** one button per port. A port that changes its side moves to the other container and keeps its column. Only directions the
  driver offers can be chosen, and only while the port is stopped.
- **Audio:** a group of four channels (1-4, 5-8, 9-12, 13-16), 8 or 16 channels, a stereo pair, one channel, or off. An input sends the chosen SDI channels.
  With a fixed channel selection, an output puts the first channels of the source on the chosen SDI channels; channels the source does not have stay silent.
- **Live pictures** show what runs through each port, about five per second, only while the window is visible. The bar at the right edge is the audio level.
- **Audio meters** opens a small floating window with the level of every channel: on an input all channels of the SDI signal, on an output all channels of the source.
  The channels that go on have a white number. Sound on channels that are not sent is pointed out. Only running ports are measured.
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
