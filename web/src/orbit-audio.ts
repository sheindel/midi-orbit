import { requiredElement } from "./dom.js";
import { createDebugger } from "./debugger.js";
import { createSongs } from "./songs.js";
import { createStream } from "./stream.js";
import { pianoSamples } from "./piano-samples.js";
import { createBrowserPlayback } from "./browser-playback.js";
import { appendGeneralMidiPrograms } from "./gm-programs.js";
import type { createMixerSynth } from "./gm-audio.js";

type Voice = {
    gain: GainNode;
    level: number;
} & (
    { kind: "oscillator"; source: OscillatorNode } |
    { kind: "piano"; source: AudioBufferSourceNode; sampleNote: number }
);

interface Track {
    index: number;
    level: HTMLInputElement;
    filter: HTMLInputElement;
    instrument: HTMLSelectElement;
    mute: HTMLInputElement;
    pan: HTMLInputElement;
    attack: HTMLInputElement;
    release: HTMLInputElement;
    resonance: HTMLInputElement;
    octave: HTMLInputElement;
    notes: HTMLOutputElement;
    voices: Map<number, Voice>;
    activeNotes: ReadonlyMap<number, number>;
    nodes?: { bus: GainNode; lowpass: BiquadFilterNode; panner: StereoPannerNode };
    snapshot?: Map<number, number>;
    sequence?: number;
    nextFragment?: number;
    timeout?: number;
}

interface AudioGraph {
    context: AudioContext;
    master: GainNode;
    vibrato: GainNode;
    piano?: { note: number; buffer: AudioBuffer }[];
    loadingPiano?: boolean;
    mixer?: Awaited<ReturnType<typeof createMixerSynth>>;
    loadingMixer?: boolean;
}

const midiDebugger = createDebugger();
const songs = createSongs();
const songStream = createStream();
const serviceId = "9f4d4662-d310-4bc5-a12b-10a55cae0001";
const noteId = "9f4d4662-d310-4bc5-a12b-10a55cae0002";
const button = requiredElement("#connect", HTMLButtonElement);
const volume = requiredElement("#volume", HTMLInputElement);
const status = requiredElement("#status", HTMLElement);
const pitchDisplay = requiredElement("#pitch", HTMLElement);
const modDisplay = requiredElement("#modulation", HTMLElement);
const pianoStatus = requiredElement("#piano-status", HTMLElement);
const mixerStatus = requiredElement("#mixer-instrument-status", HTMLElement);
const waveforms = ["sine", "triangle", "sawtooth", "square"] as const;
const gmPrefix = "gm:";
const noteNames = ["C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B"];

const tracks: Track[] = ["Live keyboard", "Song playback"].map((name, index) => {
    const template = requiredElement("#track-template", HTMLTemplateElement);
    const row = requiredElement(".track", HTMLElement, template.content).cloneNode(true);
    if (!(row instanceof HTMLElement)) throw new Error("Invalid track template");
    requiredElement("h2", HTMLElement, row).textContent = name;
    const input = (key: string) => requiredElement(`[data-control="${key}"]`, HTMLInputElement, row);
    const track: Track = {
        index, level: input("level"), filter: input("filter"),
        instrument: requiredElement('[data-control="instrument"]', HTMLSelectElement, row), mute: input("mute"),
        pan: input("pan"), attack: input("attack"), release: input("release"),
        resonance: input("resonance"), octave: input("octave"),
        notes: requiredElement("output", HTMLOutputElement, row), voices: new Map(), activeNotes: new Map(),
    };
    appendGeneralMidiPrograms(track.instrument, gmPrefix);
    track.instrument.value = "piano";
    let previousInstrument = track.instrument.value;
    for (const input of row.querySelectorAll("input")) {
        input.addEventListener("input", () => setMix(track));
    }
    track.instrument.addEventListener("input", () => {
        const instrument = track.instrument.value;
        if (instrument === previousInstrument) return;
        const changesSource = [instrument, previousInstrument].some(value => value === "piano" || value.startsWith(gmPrefix));
        previousInstrument = instrument;
        if (audio && instrument === "piano") void loadPiano(audio);
        if (audio && instrument.startsWith(gmPrefix)) void loadMixerInstruments(audio);
        if (audio && changesSource) {
            releaseTrackVoices(track, audio.context.currentTime);
            playNotes(track, track.activeNotes);
        } else {
            setMix(track);
        }
    });
    requiredElement("#tracks", HTMLElement).append(row);
    return track;
});

let audio: AudioGraph | undefined;
let bend = 0;
let wheelPitch = 8192;
let wheelModulation = 0;
let device: BluetoothDevice | undefined;
let characteristic: BluetoothRemoteGATTCharacteristic | undefined;
let hardware: number[] = [];
let hardwareExtra: number[] = [];

function waveform(track: Track): OscillatorType {
    return waveforms.find(option => option === track.instrument.value) ?? (track.index ? "sine" : "triangle");
}

function mixerProgram(track: Track) {
    const value = track.instrument.value;
    return value.startsWith(gmPrefix) ? Number(value.slice(gmPrefix.length)) : undefined;
}

function setMix(track: Track) {
    if (!track.nodes || !audio) return;
    const { bus, lowpass, panner } = track.nodes;
    const now = audio.context.currentTime;
    bus.gain.setTargetAtTime(track.mute.checked ? 0 : (Number(track.level.value) / 127) ** 2, now, 0.012);
    const cutoff = 100 * (Math.min(16000, audio.context.sampleRate * 0.45) / 100) ** (Number(track.filter.value) / 127);
    lowpass.frequency.setTargetAtTime(cutoff, now, 0.018);
    lowpass.Q.setTargetAtTime(12 * Number(track.resonance.value) / 127, now, 0.018);
    const pan = Number(track.pan.value) - 64;
    panner.pan.setTargetAtTime(pan / (pan < 0 ? 64 : 63), now, 0.012);
    for (const [note, voice] of track.voices) {
        const pitch = transposedNote(track, note);
        if (voice.kind === "piano") {
            voice.source.playbackRate.setTargetAtTime(pitchRatio(pitch, voice.sampleNote), now, 0.012);
        } else {
            voice.source.type = waveform(track);
            voice.source.frequency.setTargetAtTime(440 * pitchRatio(pitch, 69), now, 0.012);
        }
    }
    if (audio.mixer && mixerProgram(track) !== undefined) playNotes(track, track.activeNotes);
}

function transposedNote(track: Track, note: number) {
    return note + Number(track.octave.value) * 12;
}

function pitchRatio(note: number, reference: number) {
    return 2 ** ((note - reference) / 12);
}

function envelope(slider: HTMLInputElement) {
    return 0.006 + (Number(slider.value) / 127) ** 2 * 1.2;
}

function setMaster() {
    if (audio) audio.master.gain.setTargetAtTime(Number(volume.value) / 127, audio.context.currentTime, 0.02);
}

async function loadPiano(graph: AudioGraph) {
    if (graph.piano || graph.loadingPiano) return;
    graph.loadingPiano = true;
    pianoStatus.hidden = false;
    pianoStatus.textContent = "Loading grand piano samples…";
    try {
        graph.piano = await Promise.all(pianoSamples.map(async ({ note, path }) => {
            const response = await fetch(new URL(path, import.meta.url));
            if (!response.ok) throw new Error(`Piano sample download failed (${response.status})`);
            return { note, buffer: await graph.context.decodeAudioData(await response.arrayBuffer()) };
        }));
        for (const track of tracks) {
            if (track.instrument.value !== "piano") continue;
            releaseTrackVoices(track, graph.context.currentTime);
            playNotes(track, track.activeNotes);
        }
        pianoStatus.hidden = true;
    } catch (error) {
        pianoStatus.textContent = "Grand piano samples are unavailable. Piano tracks will use synth sounds.";
        console.warn("MIDI Orbit could not load its piano samples", error);
    } finally {
        graph.loadingPiano = false;
    }
}

async function loadMixerInstruments(graph: AudioGraph) {
    if (graph.mixer || graph.loadingMixer) return;
    const outputs = tracks.map(track => track.nodes?.lowpass);
    if (!outputs.every(output => output !== undefined)) return;
    graph.loadingMixer = true;
    mixerStatus.hidden = false;
    mixerStatus.textContent = "Loading General MIDI instruments…";
    try {
        const { createMixerSynth } = await import("./gm-audio.js");
        graph.mixer = await createMixerSynth(outputs);
        graph.mixer[0].wheels(wheelPitch, wheelModulation);
        for (const track of tracks) {
            if (mixerProgram(track) === undefined) continue;
            releaseTrackVoices(track, graph.context.currentTime);
            playNotes(track, track.activeNotes);
        }
        mixerStatus.hidden = true;
    } catch (error) {
        mixerStatus.textContent = "General MIDI instruments are unavailable. Those tracks will use synth sounds.";
        console.warn("MIDI Orbit could not load the Mixer instruments", error);
    } finally {
        graph.loadingMixer = false;
    }
}

async function configureAudio(preloadBoardInstruments = true) {
    if (!audio) {
        const context = new AudioContext({ latencyHint: "interactive" });
        const master = context.createGain();
        const vibrato = context.createGain();
        audio = { context, master, vibrato };
        master.connect(context.destination);
        master.gain.value = Number(volume.value) / 127;
        for (const track of tracks) {
            const bus = context.createGain();
            const lowpass = context.createBiquadFilter();
            const panner = context.createStereoPanner();
            track.nodes = { bus, lowpass, panner };
            bus.gain.value = 0;
            lowpass.type = "lowpass";
            lowpass.Q.value = 0;
            lowpass.connect(panner);
            panner.connect(bus);
            bus.connect(master);
            setMix(track);
        }
        const lfo = context.createOscillator();
        lfo.frequency.value = 5;
        vibrato.gain.value = 0;
        lfo.connect(vibrato);
        lfo.start();
    }
    const graph = audio;
    const ready = graph.context.resume();
    if (preloadBoardInstruments) {
        if (tracks.some(track => track.instrument.value === "piano")) void loadPiano(graph);
        if (tracks.some(track => mixerProgram(track) !== undefined)) void loadMixerInstruments(graph);
    }
    await ready;
    return graph;
}

function applyNotes(track: Track, notes: ReadonlyMap<number, number>) {
    track.activeNotes = notes;
    midiDebugger.notes(track.index, notes);
    if (track.index) songs.notes(notes);
    playNotes(track, notes);
    const text = [...notes.keys()].map(note =>
        noteNames[note % 12] + (Math.floor(note / 12) - 1)).join(" · ");
    const label = text || "No notes playing";
    if (track.notes.textContent !== label) track.notes.textContent = label;
}

function releaseVoice(voice: Voice, now: number, release: number) {
    voice.gain.gain.cancelAndHoldAtTime(now);
    voice.gain.gain.setTargetAtTime(0, now, release);
    voice.source.stop(now + release * 6);
}

function releaseTrackVoices(track: Track, now: number) {
    for (const voice of track.voices.values()) releaseVoice(voice, now, 0.012);
    track.voices.clear();
}

function createVoice(track: Track, graph: AudioGraph, note: number): Voice {
    const { context, piano } = graph;
    const gain = context.createGain();
    const pitch = transposedNote(track, note);
    if (track.instrument.value === "piano" && piano) {
        const sample = piano.reduce((nearest, candidate) =>
            Math.abs(candidate.note - pitch) < Math.abs(nearest.note - pitch) ? candidate : nearest);
        const source = context.createBufferSource();
        source.buffer = sample.buffer;
        source.playbackRate.value = pitchRatio(pitch, sample.note);
        return { kind: "piano", source, gain, sampleNote: sample.note, level: 0 };
    }
    const source = context.createOscillator();
    source.type = waveform(track);
    source.frequency.value = 440 * pitchRatio(pitch, 69);
    return { kind: "oscillator", source, gain, level: 0 };
}

function playNotes(track: Track, notes: ReadonlyMap<number, number>) {
    if (!audio || !track.nodes) return;
    const channel = audio.mixer?.[track.index];
    const program = mixerProgram(track);
    channel?.select(program);
    if (channel && program !== undefined) {
        channel.controls(Number(track.octave.value), Number(track.attack.value), Number(track.release.value));
        channel.notes(notes);
        return;
    }
    const { context, vibrato } = audio;
    const now = context.currentTime;
    for (const [note, voice] of track.voices) {
        if (!notes.has(note)) {
            releaseVoice(voice, now, envelope(track.release));
            track.voices.delete(note);
        }
    }
    for (const [note, velocity] of notes) {
        const existing = track.voices.get(note);
        const voice = existing ?? createVoice(track, audio, note);
        // Keep held notes at their own velocity when other notes enter or leave.
        const level = (voice.kind === "piano" ? 0.22 : 0.11) * velocity / 127;
        if (existing) {
            if (level !== existing.level) {
                existing.gain.gain.setTargetAtTime(level, now, 0.015);
                existing.level = level;
            }
            continue;
        }
        const { source, gain } = voice;
        source.connect(gain);
        gain.connect(track.nodes.lowpass);
        if (!track.index) {
            source.detune.value = bend;
            vibrato.connect(source.detune);
        }
        gain.gain.value = 0;
        gain.gain.setTargetAtTime(level, now, envelope(track.attack));
        source.onended = () => {
            if (!track.index) vibrato.disconnect(source.detune);
            source.disconnect();
            gain.disconnect();
        };
        source.start(now);
        voice.level = level;
        track.voices.set(note, voice);
    }
}

function setWheels(pitch: number, modulation: number) {
    if (!audio) return;
    if (pitch !== wheelPitch || modulation !== wheelModulation) {
        wheelPitch = pitch;
        wheelModulation = modulation;
        audio.mixer?.[0].wheels(pitch, modulation);
    }
    const now = audio.context.currentTime;
    const nextBend = (pitch - 8192) * 200 / (pitch < 8192 ? 8192 : 8191);
    if (bend !== nextBend) {
        bend = nextBend;
        for (const voice of tracks[0].voices.values()) {
            voice.source.detune.setTargetAtTime(bend, now, 0.006);
        }
        pitchDisplay.textContent = `${(bend / 100).toFixed(2)} st`;
    }
    const percent = `${Math.round(modulation * 100 / 127)}%`;
    if (modDisplay.textContent !== percent) {
        modDisplay.textContent = percent;
        audio.vibrato.gain.setTargetAtTime(modulation * 55 / 127, now, 0.014);
    }
}

function receiveControls(data: DataView) {
    const low = data.getUint8(1);
    const high = data.getUint8(2);
    const modulation = data.getUint8(3);
    if (low > 127 || high > 127 || modulation > 127) return;
    setWheels((high << 7) | low, modulation);
    const sliders = [tracks[0].level, tracks[1].level, volume, tracks[0].filter, tracks[1].filter];
    applyHardware(sliders, data, 4, hardware);
}

function applyHardware(
    sliders: (HTMLInputElement | HTMLSelectElement)[], data: DataView, offset: number, previous: number[],
) {
    sliders.forEach((slider, index) => {
        const value = data.getUint8(index + offset);
        if (value < 128 && value !== previous[index]) {
            if (slider.matches('[data-control="instrument"]')) {
                // A reconnect snapshot can contain an old knob position.
                if (previous[index] !== undefined || !slider.value.startsWith(gmPrefix)) {
                    slider.value = waveforms[value >> 5];
                }
            } else if (slider.matches('[data-control="octave"]')) {
                slider.value = String(Math.floor(value * 5 / 128) - 2);
            } else {
                slider.value = String(value);
            }
            slider.dispatchEvent(new Event("input"));
        }
        // Ignore heartbeat values so browser edits persist until a physical control moves.
        previous[index] = value;
    });
}

function receive() {
    const data = characteristic?.value;
    if (!data) return;
    if (data.byteLength === 9 && data.getUint8(0) === 1) {
        receiveControls(data);
        midiDebugger.controls(data, false);
        return;
    }
    if (data.byteLength === 13 && data.getUint8(0) === 2) {
        const sliders = (["pan", "attack", "release", "resonance", "instrument", "octave"] as const)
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
    songStream.disconnect();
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
    if (device?.gatt?.connected) {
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
        if (!device.gatt) throw new Error("Bluetooth GATT is unavailable.");
        const server = await device.gatt.connect();
        const service = await server.getPrimaryService(serviceId);
        characteristic = await service.getCharacteristic(noteId);
        characteristic.addEventListener("characteristicvaluechanged", receive);
        await characteristic.startNotifications();
        await midiDebugger.connect(service);
        const lighting = await songs.connect(service);
        await songStream.connect(service);
        if (!server.connected) throw new Error("Bluetooth disconnected.");
        midiDebugger.setLedTest(lighting.ledTest ? (button, rgb) => songs.testLed(button, rgb) : undefined, lighting.rgb);
        midiDebugger.setLightPatternControl(lighting.patterns ? mode => songs.setLightPattern(mode) : undefined, lighting.morePatterns, lighting.screenColors);
        status.textContent = "Connected. Play the Launchkey or start the demo song.";
        button.textContent = "Disconnect";
    } catch (error) {
        if (device?.gatt?.connected) device.gatt.disconnect();
        disconnected();
        status.textContent = error instanceof Error && error.name === "NotFoundError"
            ? "No device selected. Try again when MIDI Orbit is nearby."
            : "Connection failed. " + (error instanceof Error ? error.message : String(error));
    } finally {
        button.disabled = false;
    }
});

volume.addEventListener("input", setMaster);
createBrowserPlayback(async () => (await configureAudio(false)).master);

if (!navigator.bluetooth) {
    button.disabled = true;
    status.textContent = "Bluetooth is unavailable in this browser. You can still play MIDI files in Songs.";
}

if ("serviceWorker" in navigator) {
    navigator.serviceWorker.register(new URL("./sw.js", import.meta.url), { type: "module" }).catch(error => {
        console.warn("MIDI Orbit offline setup failed", error);
    });
}
