import { createDebugger } from "./debugger.js";
import { createSongs } from "./songs.js";

const midiDebugger = createDebugger();
const songs = createSongs();
const serviceId = "9f4d4662-d310-4bc5-a12b-10a55cae0001";
const noteId = "9f4d4662-d310-4bc5-a12b-10a55cae0002";
const button = document.querySelector("#connect");
const volume = document.querySelector("#volume");
const status = document.querySelector("#status");
const pitchDisplay = document.querySelector("#pitch");
const modDisplay = document.querySelector("#modulation");
const waveforms = ["sine", "triangle", "sawtooth", "square"];
const noteNames = ["C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B"];

const tracks = ["Live keyboard", "Song playback"].map((name, index) => {
    const row = document.querySelector("#track-template").content.firstElementChild.cloneNode(true);
    row.querySelector("h2").textContent = name;
    const control = key => row.querySelector(`[data-control="${key}"]`);
    const track = {
        index, level: control("level"), filter: control("filter"),
        waveform: control("waveform"), mute: control("mute"),
        pan: control("pan"), attack: control("attack"), release: control("release"),
        resonance: control("resonance"), octave: control("octave"),
        notes: row.querySelector("output"), voices: new Map(),
    };
    track.waveform.value = index ? "sine" : "triangle";
    for (const input of row.querySelectorAll("input, select")) {
        input.addEventListener("input", () => setMix(track));
    }
    document.querySelector("#tracks").append(row);
    return track;
});

let audio;
let master;
let vibrato;
let bend = 0;
let device;
let characteristic;
let hardware = [];
let hardwareExtra = [];

function setMix(track) {
    if (!track.bus) return;
    const now = audio.currentTime;
    track.bus.gain.setTargetAtTime(track.mute.checked ? 0 : (Number(track.level.value) / 127) ** 2, now, 0.012);
    const cutoff = 100 * (Math.min(16000, audio.sampleRate * 0.45) / 100) ** (Number(track.filter.value) / 127);
    track.lowpass.frequency.setTargetAtTime(cutoff, now, 0.018);
    track.lowpass.Q.setTargetAtTime(12 * Number(track.resonance.value) / 127, now, 0.018);
    const pan = Number(track.pan.value) - 64;
    track.panner.pan.setTargetAtTime(pan / (pan < 0 ? 64 : 63), now, 0.012);
    for (const [note, voice] of track.voices) {
        voice.oscillator.type = track.waveform.value;
        voice.oscillator.frequency.setTargetAtTime(noteFrequency(track, note), now, 0.012);
    }
}

function noteFrequency(track, note) {
    return 440 * 2 ** ((note - 69) / 12 + Number(track.octave.value));
}

function envelope(slider) {
    return 0.006 + (Number(slider.value) / 127) ** 2 * 1.2;
}

function setMaster() {
    if (master) master.gain.setTargetAtTime(Number(volume.value) / 127, audio.currentTime, 0.02);
}

function configureAudio() {
    if (!audio) {
        audio = new AudioContext({ latencyHint: "interactive" });
        master = audio.createGain();
        master.connect(audio.destination);
        master.gain.value = Number(volume.value) / 127;
        for (const track of tracks) {
            track.bus = audio.createGain();
            track.bus.gain.value = 0;
            track.lowpass = audio.createBiquadFilter();
            track.lowpass.type = "lowpass";
            track.lowpass.Q.value = 0;
            track.panner = audio.createStereoPanner();
            track.lowpass.connect(track.panner);
            track.panner.connect(track.bus);
            track.bus.connect(master);
            setMix(track);
        }
        const lfo = audio.createOscillator();
        lfo.frequency.value = 5;
        vibrato = audio.createGain();
        vibrato.gain.value = 0;
        lfo.connect(vibrato);
        lfo.start();
    }
    return audio.resume();
}

function applyNotes(track, notes) {
    midiDebugger.notes(track.index, notes);
    if (track.index) songs.notes(notes);
    const now = audio.currentTime;
    for (const [note, voice] of track.voices) {
        if (!notes.has(note)) {
            voice.gain.gain.cancelAndHoldAtTime(now);
            const release = envelope(track.release);
            voice.gain.gain.setTargetAtTime(0, now, release);
            voice.oscillator.stop(now + release * 6);
            track.voices.delete(note);
        }
    }
    for (const [note, velocity] of notes) {
        const level = 0.11 * velocity / (127 * Math.sqrt(notes.size));
        const existing = track.voices.get(note);
        if (existing) {
            if (level !== existing.level) {
                existing.gain.gain.setTargetAtTime(level, now, 0.015);
                existing.level = level;
            }
            continue;
        }
        const oscillator = audio.createOscillator();
        const gain = audio.createGain();
        oscillator.type = track.waveform.value;
        oscillator.frequency.value = noteFrequency(track, note);
        oscillator.connect(gain);
        gain.connect(track.lowpass);
        if (!track.index) {
            oscillator.detune.value = bend;
            vibrato.connect(oscillator.detune);
        }
        gain.gain.value = 0;
        gain.gain.setTargetAtTime(level, now, envelope(track.attack));
        oscillator.onended = () => {
            if (!track.index) vibrato.disconnect(oscillator.detune);
            oscillator.disconnect();
            gain.disconnect();
        };
        oscillator.start(now);
        track.voices.set(note, { oscillator, gain, level });
    }
    const text = [...notes.keys()].map(note =>
        noteNames[note % 12] + (Math.floor(note / 12) - 1)).join(" · ");
    const label = text || "No notes playing";
    if (track.notes.textContent !== label) track.notes.textContent = label;
}

function setWheels(pitch, modulation) {
    const now = audio.currentTime;
    const nextBend = (pitch - 8192) * 200 / (pitch < 8192 ? 8192 : 8191);
    if (bend !== nextBend) {
        bend = nextBend;
        for (const voice of tracks[0].voices.values()) {
            voice.oscillator.detune.setTargetAtTime(bend, now, 0.006);
        }
        pitchDisplay.textContent = `${(bend / 100).toFixed(2)} st`;
    }
    const percent = `${Math.round(modulation * 100 / 127)}%`;
    if (modDisplay.textContent !== percent) {
        modDisplay.textContent = percent;
        vibrato.gain.setTargetAtTime(modulation * 55 / 127, now, 0.014);
    }
}

function receiveControls(data) {
    const low = data.getUint8(1);
    const high = data.getUint8(2);
    const modulation = data.getUint8(3);
    if (low > 127 || high > 127 || modulation > 127) return;
    setWheels((high << 7) | low, modulation);
    const sliders = [tracks[0].level, tracks[1].level, volume, tracks[0].filter, tracks[1].filter];
    applyHardware(sliders, data, 4, hardware);
}

function applyHardware(sliders, data, offset, previous) {
    sliders.forEach((slider, index) => {
        const value = data.getUint8(index + offset);
        if (value < 128 && value !== previous[index]) {
            if (slider.matches('[data-control="waveform"]')) {
                slider.value = waveforms[value >> 5];
            } else if (slider.matches('[data-control="octave"]')) {
                slider.value = Math.floor(value * 5 / 128) - 2;
            } else {
                slider.value = value;
            }
            slider.dispatchEvent(new Event("input"));
        }
        // Ignore heartbeat values so browser edits persist until a physical control moves.
        previous[index] = value;
    });
}

function receive(event) {
    const data = event.target.value;
    if (data.byteLength === 9 && data.getUint8(0) === 1) {
        receiveControls(data);
        midiDebugger.controls(data, false);
        return;
    }
    if (data.byteLength === 13 && data.getUint8(0) === 2) {
        const sliders = ["pan", "attack", "release", "resonance", "waveform", "octave"]
            .flatMap(key => tracks.map(track => track[key]));
        applyHardware(sliders, data, 1, hardwareExtra);
        midiDebugger.controls(data, true);
        return;
    }
    if (data.byteLength < 2 || data.byteLength % 2) return;
    const flags = data.getUint8(1);
    const track = tracks[(flags >> 6) & 1];
    const fragment = flags & 0x3f;
    const sequence = data.getUint8(0);
    if (fragment === 0) {
        track.snapshot = new Map();
        track.sequence = sequence;
        track.nextFragment = 0;
    }
    if (!track.snapshot || sequence !== track.sequence || fragment !== track.nextFragment) return;
    ++track.nextFragment;
    for (let index = 2; index < data.byteLength; index += 2) {
        const note = data.getUint8(index);
        const velocity = data.getUint8(index + 1);
        if (note < 128 && velocity > 0 && velocity < 128) track.snapshot.set(note, velocity);
    }
    if (flags & 0x80) {
        applyNotes(track, track.snapshot);
        track.snapshot = undefined;
        clearTimeout(track.timeout);
        track.timeout = setTimeout(() => applyNotes(track, new Map()), 1500);
    }
}

function disconnected() {
    midiDebugger.disconnect();
    songs.disconnect();
    characteristic?.removeEventListener("characteristicvaluechanged", receive);
    device?.removeEventListener("gattserverdisconnected", disconnected);
    characteristic = undefined;
    device = undefined;
    hardware = [];
    hardwareExtra = [];
    for (const track of tracks) {
        clearTimeout(track.timeout);
        track.snapshot = undefined;
        if (audio) applyNotes(track, new Map());
    }
    if (audio) setWheels(8192, 0);
    status.textContent = "Bluetooth disconnected. Connect again to play.";
    button.textContent = "Connect Bluetooth";
}

button.addEventListener("click", async () => {
    if (device?.gatt.connected) {
        device.gatt.disconnect();
        disconnected();
        return;
    }

    button.disabled = true;
    try {
        const audioReady = configureAudio();
        // Request the picker in the click handler, before waiting on audio.
        const selection = navigator.bluetooth.requestDevice({ filters: [{ services: [serviceId] }] });
        [device] = await Promise.all([selection, audioReady]);
        device.addEventListener("gattserverdisconnected", disconnected);
        const server = await device.gatt.connect();
        const service = await server.getPrimaryService(serviceId);
        characteristic = await service.getCharacteristic(noteId);
        characteristic.addEventListener("characteristicvaluechanged", receive);
        await characteristic.startNotifications();
        await midiDebugger.connect(service);
        await songs.connect(service);
        status.textContent = "Connected. Play the Launchkey or start the demo song.";
        button.textContent = "Disconnect";
    } catch (error) {
        if (device?.gatt.connected) device.gatt.disconnect();
        disconnected();
        status.textContent = error.name === "NotFoundError"
            ? "No device selected. Try again when MIDI Orbit is nearby."
            : "Connection failed. " + error.message;
    } finally {
        button.disabled = false;
    }
});

volume.addEventListener("input", setMaster);

if (!navigator.bluetooth) {
    button.disabled = true;
    status.textContent = "Web Bluetooth is unavailable here. Open this page in a compatible browser over HTTPS or localhost.";
}

if ("serviceWorker" in navigator) {
    navigator.serviceWorker.register(new URL("./sw.js", import.meta.url)).catch(error => {
        console.warn("MIDI Orbit offline setup failed", error);
    });
}
