import { Sequencer, WorkletSynthesizer, type MIDIData } from "spessasynth_lib";

async function loadSoundBank() {
    const url = new URL("./samples/general-midi/GeneralUserGS.sf3", import.meta.url).href;
    const cache = await globalThis.caches?.open("midi-orbit-general-midi-v1").catch(() => undefined);
    const cached = await cache?.match(url).catch(() => undefined);
    if (cached) return cached.arrayBuffer();

    const response = await fetch(url);
    if (!response.ok) throw new Error("The General MIDI sound bank could not be downloaded.");
    const copy = cache && response.clone();
    const data = await response.arrayBuffer();
    const header = new TextDecoder().decode(data.slice(8, 12));
    if (header !== "sfbk") throw new Error("The General MIDI sound bank is invalid.");
    if (copy) await cache.put(url, copy).catch(() => undefined);
    return data;
}

async function createSynth(context: BaseAudioContext, connect: (synth: WorkletSynthesizer) => void) {
    if (!context.audioWorklet) throw new Error("Browser playback requires AudioWorklet over HTTPS or localhost.");
    const [bank] = await Promise.all([
        loadSoundBank(),
        context.audioWorklet.addModule(new URL("./spessasynth_processor.min.js", import.meta.url)),
    ]);
    const synth = new WorkletSynthesizer(context, { decodedSampleBudget: 48 * 1024 * 1024 });
    try {
        connect(synth);
        await synth.isReady;
        await synth.soundBankManager.addSoundBank(bank, "GeneralUser GS");
    } catch (error) {
        synth.destroy();
        throw error;
    }
    return synth;
}

export async function createMixerSynth(outputs: readonly AudioNode[]) {
    // Board tracks have their own outputs and remain independent of the file sequencer.
    const synth = await createSynth(outputs[0].context, synth => {
        outputs.forEach((output, channel) => synth.connectChannel(output, channel));
    });
    synth.setSystemParameter("effectsEnabled", false);
    return outputs.map((_, channel) => {
        const part = synth.midiChannels[channel];
        let selectedProgram: number | undefined;
        let lastOctave = 0;
        let lastAttack = 64;
        let lastRelease = 64;
        const sounding = new Set<number>();
        return {
            select(program: number | undefined) {
                if (selectedProgram === program) return;
                if (selectedProgram !== undefined) synth.controllerChange(channel, 120, 0);
                sounding.clear();
                selectedProgram = program;
                if (program !== undefined) synth.programChange(channel, program);
            },
            controls(octave: number, attack: number, release: number) {
                if (octave !== lastOctave) {
                    part.setSystemParameter("keyShift", octave * 12);
                    sounding.clear();
                    lastOctave = octave;
                }
                // Start with the patch's own envelope at the Mixer defaults.
                const nextAttack = 64 + Math.round(attack * 63 / 127);
                const nextRelease = Math.max(0, 64 + Math.round((release - 14) * 63 / 113));
                if (nextAttack !== lastAttack) {
                    synth.controllerChange(channel, 73, nextAttack);
                    lastAttack = nextAttack;
                }
                if (nextRelease !== lastRelease) {
                    synth.controllerChange(channel, 72, nextRelease);
                    lastRelease = nextRelease;
                }
            },
            wheels(pitch: number, modulation: number) {
                synth.pitchWheel(channel, pitch);
                synth.controllerChange(channel, 1, modulation);
            },
            notes(notes: ReadonlyMap<number, number>) {
                for (const note of sounding) {
                    if (!notes.has(note)) {
                        synth.noteOff(channel, note);
                        sounding.delete(note);
                    }
                }
                for (const [note, velocity] of notes) {
                    if (sounding.has(note)) continue;
                    synth.noteOn(channel, note, velocity);
                    sounding.add(note);
                }
            },
        };
    });
}

export async function createGeneralMidi(output: AudioNode) {
    const synth = await createSynth(output.context, synth => synth.connect(output));
    const sequencer = new Sequencer(synth, { skipToFirstNoteOn: false });
    sequencer.eventHandler.timeDelay = 0;
    sequencer.loopCount = 0;
    let previewChannel = 16;
    let allocatedChannels = synth.midiChannels.length;
    const previewNotes = new Map<number, number>();

    function stopPreview() {
        for (const [note, timeout] of previewNotes) {
            clearTimeout(timeout);
            synth.noteOff(previewChannel, note);
        }
        previewNotes.clear();
    }

    return {
        sequencer,
        async load(binary: ArrayBuffer, fileName: string) {
            stopPreview();
            const song = await new Promise<MIDIData>((resolve, reject) => {
                const events = sequencer.eventHandler;
                const cleanup = () => {
                    events.removeEvent("songChange", "browser-load");
                    events.removeEvent("midiError", "browser-load");
                };
                events.addEvent("songChange", "browser-load", ({ midiData }) => {
                    cleanup();
                    resolve(midiData);
                });
                events.addEvent("midiError", "browser-load", error => {
                    cleanup();
                    reject(error);
                });
                sequencer.loadNewSongList([{ binary, fileName }]);
            });
            // Keep previews outside every MIDI port the file uses.
            previewChannel = 16 + Math.max(0, ...song.portChannelOffsetMap.filter(Number.isFinite));
            allocatedChannels = Math.max(allocatedChannels, synth.midiChannels.length);
        },
        audition(program: number, note: number) {
            for (; allocatedChannels <= previewChannel; ++allocatedChannels) synth.addNewChannel();
            const previous = previewNotes.get(note);
            if (previous !== undefined) {
                clearTimeout(previous);
                synth.noteOff(previewChannel, note);
            }
            synth.programChange(previewChannel, program);
            synth.noteOn(previewChannel, note, 100);
            previewNotes.set(note, window.setTimeout(() => {
                synth.noteOff(previewChannel, note);
                previewNotes.delete(note);
            }, 450));
        },
    };
}
