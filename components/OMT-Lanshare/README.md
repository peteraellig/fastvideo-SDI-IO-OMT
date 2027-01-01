# FastVideo OMT LANshare

(Project folder: OMT-Lanshare. Internal names, settings folder and firewall rules: FastVideo Browser2.)

Watch **OMT** and **NDI** sources in Safari on an iPad (or any browser) in the local network, with low
latency over WebRTC. Native version (C++ on the GPU, Go server) based on FastVideo Native; no Python.

## Use

1. Run `Start.cmd`. The program window opens with the setup page; closing the window stops everything.
2. Setup page, button **⚙ Settings**: name, port, picture size (Proxy 640×360, 720p, 1080p, UHD), codec
   (H.264, H.265), frame rate (as the source, or max. 25/30p: 50 and 60 are halved), bandwidth to the viewers
   (low 50 %, normal, high 175 %) and the normal bit rate per size and codec (Mbit/s, 0.2–80, "Defaults").
   Proxy also suggests low quality to an OMT sender (`omt_receive_setsuggestedquality`); the sender decides.
   **Access code** (4 to 32 characters, empty = open): each device enters it once and stays signed in for
   90 days; a new code signs all devices out. After 5 wrong codes a device waits 5 minutes. This PC needs no
   code over `localhost`. The setup page itself opens only on this PC (`localhost`).
3. Once: **Open firewall…** and confirm the Windows administrator prompt.
4. On the iPad open `http://fastvideo.local:8895/` (your name and port; with port 80 just
   `http://fastvideo.local`). The IP addresses shown work too.
5. Tap a source. Choose the audio: pair 1/2 … 7/8, or one channel 1–8 on both sides. The speaker button
   switches the sound of this device off and on.
6. Weak network: **Picture: Proxy** in the bar of that device. It gets 640×360 with at most 25/30 pictures
   per second (proxy bit rate of the table); the other devices keep the full picture.

Several devices can watch the same source: it is received and encoded once per picture choice (full and
proxy run at the same time only while someone watches each). Each device chooses its own source, picture
and audio. With "max. 25/30p" a source whose frames hold both fields (OMT 50i) is woven into full frames
(as PsF): still pictures keep all lines, fast motion shows combing. The picture size is a maximum; smaller sources are not enlarged. Changing size, codec,
frame rate, bit rate or port reconnects all viewers. H.265 needs Safari 18 or newer.

## Install on another PC

`installer\Build-Installer.ps1` creates `dist\FastVideo-OMT-LANshare-Setup-<version>.exe`. The setup
installs to Program Files, offers a desktop shortcut and opens the firewall. NDI needs NDI Tools there.

## Parts

- `native\` → `bin\fvb-media.exe`: one process per watched source. Receive, GPU colour conversion,
  deinterlacing and scaling, NVENC or Intel Quick Sync. No CPU encoding fallback.
- `server\` → `bin\fvb.exe`: web pages, WebRTC (Pion), Opus per audio choice, name (mDNS), firewall.
- FastVideo IO-SDI-OMT contains both as `lanshare\bin` and runs `fvb.exe --child` (`server\child.go`): same settings, same port,
  so only one of the two programs can share at a time. `installer\Stage.ps1` collects the files for both setups.
- `fastvideo-update.exe` (project `..\fastvideo_updater`): looks for a newer version on fastvideo.ch and asks in its own window
  (`server\update.go`). Only in the separately installed LANshare.
- `Build.ps1` builds both (Visual Studio C++, Go SDK, modules already cached). `VERSION` is the version.
- `vendor\`: FFmpeg (LGPL shared build), libomt/libvmx, libopus. NDI needs the NDI runtime (NDI Tools).

## Notes

- Use it in your own network only. The page is plain HTTP: the access code keeps other users of the network
  out, but not someone who records the network traffic. Picture and sound are encrypted (WebRTC).
- Setup page, settings and firewall are only available on the PC itself, over `localhost`.
- Settings and log: `%LOCALAPPDATA%\FastVideoBrowser2`.
- UHD output needs a fast card: on a Quadro RTX 4000 a UHD50 source reached about 40 fps in UHD;
  UHD25 and UHD50 to 1080p ran at full rate.
- Test source with eight tones: `bin\fvb-media.exe --test-sender SECONDS WIDTH HEIGHT FPS [interlaced]`.
- Both pages show a small credits line: OMT, FFmpeg (LGPL) and the NDI® trademark notice with a link to
  https://ndi.video/. NDI® is a registered trademark of Vizrt NDI AB. The NDI runtime is not bundled.
