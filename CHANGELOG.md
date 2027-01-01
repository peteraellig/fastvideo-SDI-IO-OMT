# Changelog

## 2.2.0.0 (2027-01-01)

- **LANshare is built in:** the button "LANshare" opens its window with a switch, the address for the iPad and all its settings. It shows the OMT and NDI sources of the network in the browser of an iPad, phone or computer; running SDI inputs are in its list by themselves and keep sending as OMT or NDI at the same time.
- It is a process of its own. If it ends unexpectedly the SDI ports go on and it comes back by itself. If it was on, it starts with the program.
- It needs an NVIDIA graphics card or Intel Quick Sync. This is checked at the program start; without one the window says why it cannot be switched on.
- The separately installed FastVideo OMT LANshare has the same settings and port: only one of them can be on.
- Contains LANshare 0.1.0.26: pairs of channels are played in stereo in the browser (they were mixed to mono), and a failed start is in its log file.
- **Update note:** a newer version is announced at the program start in a window of its own (can be switched off there) and with a button above the ports. It can be installed from there; nothing is loaded without a click.
- The log has LANshare as a choice of its own.
- The program file is now `fastvideo-io-sdi-omt.exe` (before: `SdiConverter2.exe`). The setup removes the old one; all settings are kept. The GitHub repository is now `fastvideo-SDI-IO-OMT`.

## 2.1.0.4 (2027-01-01)

- **Audio meters:** a small floating window with the level of every channel of all ports, in dBFS. It stays above other programs (can be switched off) and when the main window is minimised, and remembers its place. An input shows all channels of the SDI signal, an output all channels of its source; the channels that go on are marked.
- The window says in words what it finds: level, silent, no audio, or sound only on channels that are not sent.
- **Audio bar at the picture** of every running port: the loudest of the channels that go on.
- **A port used by another program is grey** and cannot be operated until it is free. Start all leaves it out and says so. It no longer counts as a warning or an error.

## 2.1.0.3 (2027-01-01)

- **New window.** Two containers, outputs above and inputs below. One button per port shows IN or OUT; a port that changes its side moves to the other container and keeps its column. No more cables to draw.
- **Sources in a list** at each output, OMT and NDI together, with Refresh next to it.
- **Live pictures** at every running port, about five per second. They are made on a thread of low priority and only while the window is visible.
- **Log of all ports** at the bottom: only warnings and errors, only one port, copy, clear.
- **Warning triangle at the port** and a word in the status when something is wrong: no signal, no source, losses, port in use, error. It goes away by itself when the cause is gone.
- **More audio choices:** groups 1 to 4 with four channels each, mono channels 9 to 16.
- A fault that lasts fills one line of the log instead of one line every few seconds.
- Each port has a Settings button: buffer, OMT quality, name handling, NDI level, restart, start with the program, figures.
- New ports send as "SDI 1", "SDI 2" … until another name is typed. Existing settings stay.

## 2.1.0.2 (2027-01-01)

- **Audio with 8 or 16 channels**, for inputs and outputs, over OMT and NDI. Every channel keeps its number; channels the source does not have stay silent.
- The log of an output says how many audio channels the source sends. A port with too few audio channels says so.

## 2.1.0.1 (2027-01-01)

- Name and logo are now FastVideo IO-SDI-OMT. The SDI inputs were checked with real signals; the engine is unchanged.

## 2.1.0.0 (2027-01-01)

- **New name:** FastVideo SDI-IO (before: SDI Converter 2). An update keeps all settings.
- **New window** in the look of FastVideo Media Player. The ports of the card are drawn as the driver reports them, each with an IN / OUT switch; sources are connected by dragging a cable. The table and the tabs are gone.
- **Names with umlauts** now work for senders and sources; before, they were announced unreadable and could not be received.
- **Format changes:** pictures of the old format can no longer reach an output that starts in a new format.
- **Sound that is not 48 kHz** no longer stops an OMT output; the picture plays without sound and the program says so.
- **Full speed:** Windows no longer slows the engines down in the background or puts the PC to sleep while ports run.
- An engine that hangs is ended and restarted. Two ports cannot send under the same name. The program can only be open once.
- An unreadable settings file is kept as `channels.json.bad` instead of being overwritten.
- The receiver count no longer shows two for every receiver.

## 2.0.0.2 (2026-12-23)

Note: I'm only talking about Blackmagic SDI cards here; the test was conducted using a DeckLink Duo2 in a Thunderbolt 2 dock. Other SDI brands and their drivers may behave differently. 

Latencies measured and optimized: 
## SDI → OMT: 
about 1 frame, or roughly 20 ms. It can’t be any shorter, because the card doesn’t output a frame until it has been received in its entirety. Compression with VMX and transmission take only a few milliseconds.
## OMT → SDI:
Over SDI, a frame arrives line by line, spread out over the entire frame duration. At 50p, that’s 20 ms. The card writes the lines to memory and doesn’t output the frame until the last line is there. Blackmagic’s programming interface only delivers complete frames.
The card transmits continuously at its own clock rate. Once a frame has finished transmitting, the next one must already be fully available; otherwise, there will be a black screen or a repeated frame. Added to this is the buffer margin, since the transmitter and the SDI card cannot operate at the same clock rate. Connecting the card to genlock does not change this.

Previously approx. 80 ms
New buffer settings (test them yourself)
Buffer 3 = ~60 ms, 
Buffer 2 = ~40 ms

## 2.0.0.1 (2026-11-23)

- **NDI audio level.** Each channel has a new audio-level checkbox. By default, the audio level stays unchanged. Selecting the checkbox applies the NDI reference level (+20 dB). Both settings preserve the audio level on a round trip between SDI and NDI.
- **Self-healing and startup.**
  - An output waits for its source for as long as necessary.
  - Automatic restart is enabled by default. If an engine fails, it restarts after 3 seconds. Repeated failures increase the delay up to a maximum of 30 seconds.
  - Select the startup checkbox on a channel to start it automatically when the program opens.
- **Clock differences.** The output smoothly adjusts its playback rate to follow the source clock and resamples the audio, avoiding pops and frame skips caused by clock drift.
- **SD video.** PAL and NTSC are reported with a 4:3 aspect ratio and the BT.601 color space.
- **Frame rate.** Minor differences in frame-rate notation, such as 5994/100 instead of 60000/1001, no longer cause the program to crash.
- **Format changes.** A single corrupted frame no longer triggers a restart with a black screen. The output switches only after it receives 10 consecutive frames in the new format.
- **NDI with an alpha channel.** The converter now accepts these sources, converts the video to UYVY and discards the alpha channel.
