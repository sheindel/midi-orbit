# USB MIDI ESP32

This project contains a Linux MIDI monitor and MIDI Orbit, a USB-MIDI host
and round-screen visualizer for the Waveshare ESP32-S3-Touch-LCD-2.1.

## Linux MIDI monitor

Run this on the Linux computer with the USB MIDI keyboard plugged in. It uses
Python 3 and the ALSA utilities (`alsa-utils`).

```sh
python3 midi_monitor.py --list
python3 midi_monitor.py 24:0
```

Replace `24:0` with the source beside your keyboard. Play a few notes, move a
wheel, or turn a knob. The monitor prints events with their MIDI channel and
values, such as note number and velocity or controller number and value.
Press Ctrl+C to stop.

To inspect the incoming MIDI bytes in hex, list the hardware ports and select
the one with an input direction beside your keyboard.

```sh
python3 midi_monitor.py --raw
python3 midi_monitor.py --raw hw:2,0,0
```

Replace `hw:2,0,0` with the port from the list. For example, `90 3C 64` is a
Note On on MIDI channel 1, note 60 (middle C), with velocity 100. Raw mode also
shows MIDI clock and active sensing bytes when the keyboard sends them.

## MIDI Orbit on the ESP32

The round display puts each pitch class at a different position and color.
Higher octaves appear farther from the center. Hold a chord to light several
points at once, and play harder for brighter, larger pulses. Released notes
fade out. The pitch-bend wheel swings the notes around the dial, and the
mod wheel makes the ripples spread farther.

The UART console reports USB endpoint discovery and playback metrics. Raw input
packets are available at debug log level for the `midi` tag.

### Build and run

The firmware targets the Waveshare ESP32-S3-Touch-LCD-2.1. The USB-to-UART
Type-C port stays connected to the computer for power, flashing, and logs.
The keyboard goes through the adapter to the native USB Type-C port.

The [Waveshare schematic](https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-2.1/ESP32-S3-Touch-LCD-2.1_schematic_diagram.pdf)
shows device-side CC pull-downs and an input-only VBUS path at the native
connector. The test keyboard enumerated through the adapter and sent
note-on and note-off packets. VBUS was not measured. A keyboard that
depends on bus power may need a separate protected 5 V host supply.

With ESP-IDF 6.1.1 and CMake 3.22 or later installed, activate ESP-IDF and run from the repository root:

```sh
idf.py -C firmware set-target esp32s3
idf.py -C firmware -p /dev/ttyACM0 flash monitor
```

Pick the Waveshare USB-to-UART port if your device node differs. The UART
console is 115200 baud. Look for `USB device enumerated`, then `MIDI ready`.
With debug logging enabled, each `USB-MIDI` line shows a USB-MIDI 1.0 event packet in hex, including the
USB-MIDI header byte. For example, `USB-MIDI 09 90 3C 7F` is note 60 at
velocity 127 on channel 1. Press Ctrl+] to exit the ESP-IDF monitor.

The LCD initialization and RGB pin mapping follow the [Waveshare board example](https://docs.waveshare.com/ESP32-S3-Touch-LCD-2.1/Resources-And-Documents).

### Launchkey 49 MkII pad feedback

With pad InControl off, play the piano keys on MIDI channel 1. Successive
keys step through the RGB pads in physical row order. Chords can light
multiple pads, octave groups use blue, green, and red, and hard strikes
accent briefly in white. Each pad stays lit while a mapped key is held and leaves
a short trail on release. The effect runs on the ESP32, including with
the browser closed.

In **Keyboard → Key lighting patterns**, choose an effect and click **Set
pattern**. Ripple sends overlapping waves away from struck keys, and Color
wash lights the pad grid in the latest note’s octave color. Chord bloom
grows colored regions around held notes. Velocity comets travel faster
and farther on harder strikes. Bass and treble sends blue and red waves
from opposite edges, with white where they meet. Note ghosts fade through
dimmer shades after release. Step sequencer scans the 16 pads at 120 BPM
with two steps per beat. Tap physical pads to toggle steps, or set the
pattern again to clear them. Pads assigned manually stay reserved until
the keyboard reconnects.

Look for `MIDI OUT ready` in the UART log. A green pad command such as
`19 9F 24 40` sends note 36 with palette value 64 on MIDI channel 16 over
USB cable 1 (the second USB MIDI port, InControl). Palette value zero
turns the previous pad off. [Novation's MkII programmer's reference](https://fael-downloads-prod.focusrite.com/customer/prod/s3fs-public/novation/downloads/10535/launchkey-mk2-programmers-reference-guide.pdf)
documents the pad map and LED commands.

### Playback and simulated strip

Send a single key over the 115200-baud UART console.

| Key | Action |
| --- | --- |
| `p` | Play the bundled song and switch to the static playback screen |
| `s` | Stop playback and clear playback notes |
| `v` | Switch between the animated and static screens |
| `b` | Loop the score for 10 seconds with Orbit animation, then 10 seconds with the static screen |
| `m` | Print MIDI timings, USB queue statistics, and the current simulated pixel buffer |

The simulated strip has 49 pixels mapped to MIDI notes 36–84. Each byte is
the current velocity for that key, with zero indicating an unlit pixel.
Play the Launchkey during the benchmark to exercise incoming MIDI alongside
scheduled USB output. The benchmark reports the worst input-to-router delay
and scheduler lateness in microseconds, queue peaks and drops, completed
USB note-offs versus scheduled note-offs, and the number of simulated frame
updates. USB note-off counts can differ at a phase boundary if a transfer is
still in flight. The static mode keeps the RGB panel scanning and pauses the
animation task between status changes.

`firmware/songs/orbit_demo.mid` is the source for the embedded song. To use a
different format 0 or 1 MIDI file, install the Python package `mido`, regenerate
the header, and rebuild:

```sh
python3 tools/compile_song.py path/to/song.mid > firmware/main/demo_song.h
```

### Bluetooth audio prototype

Open the published [MIDI Orbit Audio](https://sheindel.github.io/midi-orbit/)
in a browser that supports Web Bluetooth. GitHub Pages serves the static app
over HTTPS. MIDI messages travel directly between the ESP32 and the browser.

In **Songs**, select a MIDI file and choose **Play in browser**, or play the
built-in demo. Browser playback follows General MIDI instrument assignments
and plays percussion. Use position and speed to revisit a passage or slow it
down. Under **Try an instrument**, tap a key to load the sound bank, then
choose from 128 melodic programs and play the keys to hear it.
Browser playback and instrument previews use the master volume and work
without Bluetooth. After the app and sound bank have been cached, they also
work offline.

For local development, use Node.js 24 and Python 3. From the workspace root, run:

```sh
npm --prefix web ci
npm --prefix web run dev
```

The TypeScript sources are in `web/src`. Use `npm --prefix web run typecheck`
to check both the app and its service worker, and `npm --prefix web run build`
to regenerate the static files in `web/dist`. GitHub Pages builds and serves
that same directory.

Open [MIDI Orbit Audio](http://localhost:8000) in a browser with Web Bluetooth,
click **Connect Bluetooth**, and select **MIDI Orbit**. Play the Launchkey
or send `p` over the board's UART to hear the demo. For a phone test, serve the
same two files over trusted HTTPS and use a compatible browser.

The app uses a custom BLE GATT service and mixes **Live keyboard** and
**Song playback** independently. Both tracks default to a sampled Yamaha C5
grand piano. Use each track's **Instrument** menu to choose from the
Yamaha C5, four synth waveforms, and all 128 General MIDI instruments.
Each track has its own mixer, envelope, and octave controls. The same
note can sound on both tracks, with independent
note release and sustain. Piano tracks use the original synth sound while
the app loads the samples and if the samples are unavailable. Once the app
is cached, the piano samples are available offline.

The piano uses Alexander Holm's [Salamander Grand Piano recordings](https://github.com/Tonejs/audio/blob/efd8296360f9526e379bfbe5c1698ff54d6a1d34/salamander/README)
under [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).

Leave the Launchkey's potentiometer and fader InControl buttons off to use
these Basic mode mappings:

| Launchkey control | Browser response |
| --- | --- |
| Pitch wheel | Live pitch bend, ±2 semitones |
| Mod wheel | Live vibrato depth |
| Faders 1 and 2 | Live and song levels |
| Faders 3 and 4 | Live and song stereo pan |
| Faders 5 and 6 | Live and song attack |
| Faders 7 and 8 | Live and song release |
| Fader 9 | Master volume |
| Knobs 1 and 2 | Live and song filter cutoff |
| Knobs 3 and 4 | Live and song filter resonance |
| Knobs 5 and 6 | Select a synth waveform for the live and song tracks |
| Knobs 7 and 8 | Live and song octave |
| Play, Stop, Loop | Start the demo, stop it, or toggle repeat |

The three InControl buttons select the control mode for the pads, faders,
and knobs. The two round buttons next to the RGB pads are distinct from the
Track and transport buttons. The 16 square pads and both round buttons
have documented LED commands. MIDI Orbit uses the square pads for
key-reactive lighting and exposes both round LEDs in the browser.
[Launchkey MkII programmer's reference](https://fael-downloads-prod.focusrite.com/customer/prod/s3fs-public/novation/downloads/10535/launchkey-mk2-programmers-reference-guide.pdf)

Refresh the page and reconnect after flashing. The browser releases its
voices on disconnect or if updates stop. USB MIDI, the screen, and local
playback can run with the browser closed.

### Upload songs and record MIDI

Open **Songs** in the browser app, connect Bluetooth, then choose a format 0
or 1 `.mid` file and click **Upload**. The browser follows tempo changes and
sends up to 2,048 channel events to the board. **Play on board** or the
Launchkey's Play button selects the uploaded song if one is loaded. The
built-in demo is available after a reset. Uploads and takes live in board
RAM until reset.

**Record** captures live USB MIDI events with timestamps on the board. Play
some notes, click **Finish recording**, then **Download MIDI** to save a
Standard MIDI File. You can also toggle recording with the Launchkey's Record
button and use **Refresh board status** to see the take.

The Songs view reports Bluetooth upload time, Play-to-first-browser-note
time (including any opening silence in the song), and the ESP32's worst
scheduler lateness. Use **Refresh board status** after playback for the final
scheduler reading. Playback uses the board clock after upload.

### Stream MIDI with a buffer

In **Songs**, select a `.mid` file, choose a **Prebuffer** target, and click
**Stream selected file**. The ESP32 starts on its own clock once it has the
requested lookahead, has a full queue, or has received the end of a short
song. The stream has a 512-event queue. As the board plays events, the browser
uses the reported free slots to send more. Streaming accepts longer files
than the 2,048-event full upload and needs the browser to stay connected.

The app tries up to 16 events per Bluetooth write and falls back to two
if the link rejects a larger packet. The metrics show buffer duration,
queue space, events per second during writes, scheduler delay, and
underruns. **Pause sender** withholds new events while buffered notes keep
playing. When that queue empties, the board releases playback notes,
pauses its song clock, and resumes when the buffer refills. Any notes
sounding across the gap end at the underrun. Live keyboard input continues.

### Keyboard and raw MIDI debugger

The **Keyboard** view shows which of the 49 keys are sounding on each track.
It also follows transmitted fader, knob, and wheel positions. Pad and button
activity reflects USB events received while the debugger is open.

In **Keyboard → InControl status**, select **Read keyboard status** to
query the Launchkey. The reply reports the pad, knob, and fader InControl
LEDs and the Mute/Solo LED. **Raw MIDI** also shows the outgoing query
(`19 9F 0B 00`) and any response.

In **Keyboard → RGB pad lighting**, turn pad InControl off, select one of
the 16 square pads or two round pads, and apply **Solid**, **Flash**,
**Pulse**, or **Off**. Flash alternates the selected color with an
alternate color or darkness. Manually controlled square pads keep their
lighting settings during normal key playback until the keyboard is
reconnected. **Raw MIDI** shows the outgoing lighting messages.

In **Keyboard → Button LED test**, turn off the pad and fader InControl
buttons and select **Upper round**, **Lower round**, or **Mute/Solo**.
The ESP32 sends a two-second pulse to the selected LED. Check the physical
light, then press and release the same button to check input on the
diagram. The diagram's LED highlight reflects completed USB writes.
Update the firmware and browser app to use the test.

The **Raw MIDI** view shows the most recent 300 USB-MIDI event packets with
direction, cable number, board timestamp, all four original bytes, and a
decoded label. Capture subscribes to a separate BLE characteristic while
the debugger is open. The ESP32 uses a bounded queue, so a busy link can
drop trace packets without blocking normal MIDI. The app reports observed
sequence gaps. **Pause** stops capture and **Clear** removes the displayed
history. Upgrade the board firmware and reconnect to enable raw capture.

## Bench notes

### Keyboard and USB host

- The Linux baseline used ALSA source `20:0`. It recorded 65 note-ons, 65
  note-offs, 427 control changes, and 40 pitch bends. ALSA showed channel 1
  as channel 0 in that decoded capture.
- Keep the Waveshare USB-to-UART port connected to the computer and plug the
  keyboard into the native OTG port through the USB-C to USB-A adapter.
  On the test computer, the Waveshare's CH343P bridge was `/dev/ttyACM0`
  (USB ID `1a86:55d3`). Use the bridge for flashing and logs.
- The keyboard enumerated as `1235:007c`. Its MIDIStreaming interface is
  interface 1, alternate setting 0. Endpoint `0x81` is interrupt IN. The first
  firmware enumerated the keyboard but initially looked only for bulk IN.
  The working example accepts both bulk and interrupt IN.
- A verified key press and release yielded `09 90 47 7F` and `08 80 47 00`
  respectively. The first byte is the USB-MIDI cable and code index.
  The remaining bytes are the MIDI message. Mod wheel events arrived on CC 1.

### Round display and frame drift

- The ST7701S uses SPI for setup and a 480 × 480 RGB565 interface for pixels.
  The TCA9554 expander controls LCD reset and chip select. The example uses
  octal PSRAM for the two RGB framebuffers and the static background.
- The first animation appeared to shift across the panel during playback.
  The follow-up build lowered the pixel clock from 15 MHz to 12 MHz,
  staged scanout through internal RAM bounce buffers of 10 lines each,
  and waited for the bounce buffer frame-completion callback before reusing
  a framebuffer. The updated build reached its first frame and kept receiving
  MIDI during the hardware test. The user accepted this version.
- If drift returns, watch the outer dial and labels. Their coordinates stay
  fixed, while pitch bend intentionally rotates active note effects.

### Playback and Bluetooth baseline

- The ESP-IDF 5.2.2 test build played 379 scheduled events in each 10-second
  phase with the Launchkey connected. Worst scheduling lateness was 865 µs
  with Orbit animation and 825 µs with the static screen. Both phases
  completed 170 of 170 USB note-offs with zero transmit drops or errors.
  The simulated 49-pixel buffer was clear after playback stopped.
- This benchmark used the simulated pixels and no incoming key presses.
  Repeat with a physical strip and live input to measure the full workload.
- A Linux Bluetooth client subscribed to the board, received a six-note
  playback chord, and received an empty note snapshot after Stop.

### Source and recovery

- `midi_monitor.py` wraps ALSA's decoded and raw MIDI tools on Linux.
- `firmware/main/midi_dump.c` discovers the MIDI endpoints, logs raw USB packets,
  and sends Launchkey MkII pad feedback.
- `firmware/main/orbit.c` turns MIDI events into animation on the round display.
- `firmware/main/orbit_panel.c` configures the LCD and manages RGB scanout.
- The 16 MiB flash backup taken before the first test was saved at
  `/tmp/waveshare-lcd21-original-flash.bin`. That is a temporary host path.
