import { requiredElement } from "./dom.js";
import { appendGeneralMidiPrograms } from "./gm-programs.js";
import type { createGeneralMidi } from "./gm-audio.js";

type BrowserSynth = Awaited<ReturnType<typeof createGeneralMidi>>;
type SongSource = File | "demo";

function clock(seconds: number) {
    const whole = Math.floor(seconds);
    return `${Math.floor(whole / 60)}:${String(whole % 60).padStart(2, "0")}`;
}

export function createBrowserPlayback(openAudio: () => Promise<AudioNode>) {
    const file = requiredElement("#song-file", HTMLInputElement);
    const play = requiredElement("#browser-play", HTMLButtonElement);
    const stop = requiredElement("#browser-stop", HTMLButtonElement);
    const demo = requiredElement("#browser-demo", HTMLButtonElement);
    const position = requiredElement("#browser-position", HTMLInputElement);
    const time = requiredElement("#browser-time", HTMLElement);
    const speed = requiredElement("#browser-speed", HTMLSelectElement);
    const status = requiredElement("#browser-status", HTMLElement);
    const instrument = requiredElement("#audition-instrument", HTMLSelectElement);
    const keys = requiredElement("#audition-keys", HTMLElement);
    const auditionStatus = requiredElement("#audition-status", HTMLElement);
    let pendingEngine: Promise<BrowserSynth> | undefined;
    let engine: BrowserSynth | undefined;
    let source: SongSource | undefined = file.files?.[0];
    let loaded: SongSource | undefined;
    let loading = false;
    let playing = false;
    let scrubbing = false;
    let animation = 0;

    function showPosition(seconds: number, duration: number) {
        position.value = String(Math.max(0, Math.min(duration, seconds)));
        time.textContent = `${clock(Number(position.value))} / ${clock(duration)}`;
        position.setAttribute("aria-valuetext", `${clock(Number(position.value))} of ${clock(duration)}`);
    }

    function updateControls() {
        play.disabled = !source || loading;
        play.textContent = playing ? "Pause" : "Play in browser";
        demo.disabled = loading;
        stop.disabled = position.disabled = !loaded || loading;
        position.max = String(loaded && engine ? engine.sequencer.duration : 0);
        for (const key of keys.querySelectorAll("button")) key.disabled = loading;
    }

    function followPlayback() {
        if (!playing || !engine) return;
        if (!scrubbing) {
            showPosition(engine.sequencer.currentTime, engine.sequencer.duration);
        }
        animation = requestAnimationFrame(followPlayback);
    }

    function pause() {
        if (playing) engine?.sequencer.pause();
        playing = false;
        cancelAnimationFrame(animation);
    }

    async function getEngine() {
        const output = await openAudio();
        pendingEngine ??= (async () => {
            const { createGeneralMidi } = await import("./gm-audio.js");
            const result = await createGeneralMidi(output);
            instrument.replaceChildren();
            appendGeneralMidiPrograms(instrument);
            instrument.disabled = false;
            result.sequencer.eventHandler.addEvent("songEnded", "browser-controls", () => {
                if (!playing) return;
                pause();
                showPosition(result.sequencer.duration, result.sequencer.duration);
                updateControls();
            });
            engine = result;
            return result;
        })().catch(error => {
            pendingEngine = undefined;
            throw error;
        });
        return pendingEngine;
    }

    async function start(selected: SongSource, restart = false) {
        pause();
        source = selected;
        loading = true;
        updateControls();
        const name = selected === "demo" ? "Orbit Demo" : selected.name;
        status.textContent = engine ? `Opening ${name}…` : "Loading General MIDI instruments…";
        try {
            if (selected !== "demo" && selected.size > 16 * 1024 * 1024) {
                throw new Error("Choose a MIDI file under 16 MB.");
            }
            const player = await getEngine();
            if (source !== selected) return;
            if (loaded !== selected) {
                loaded = undefined;
                let data: ArrayBuffer;
                if (selected === "demo") {
                    const response = await fetch(new URL("./orbit_demo.mid", import.meta.url));
                    if (!response.ok) throw new Error("The demo could not be loaded.");
                    data = await response.arrayBuffer();
                } else {
                    data = await selected.arrayBuffer();
                }
                if (source !== selected) return;
                await player.load(data, name);
                if (source !== selected) return;
                loaded = selected;
            }
            const { sequencer } = player;
            if (restart || sequencer.isFinished) {
                sequencer.currentTime = 0;
                showPosition(0, sequencer.duration);
            }
            sequencer.playbackRate = Number(speed.value);
            sequencer.play();
            playing = true;
            followPlayback();
            status.textContent = name;
        } catch (error) {
            if (source === selected) status.textContent = error instanceof Error ? error.message : "Could not play this MIDI file.";
        } finally {
            loading = false;
            updateControls();
        }
    }

    file.addEventListener("change", () => {
        pause();
        source = file.files?.[0];
        loaded = undefined;
        status.textContent = "";
        showPosition(0, 0);
        updateControls();
    });
    play.addEventListener("click", () => {
        if (playing) {
            pause();
            updateControls();
        } else if (source) {
            void start(source);
        }
    });
    stop.addEventListener("click", () => {
        if (!engine || !loaded) return;
        pause();
        engine.sequencer.currentTime = 0;
        showPosition(0, engine.sequencer.duration);
        updateControls();
    });
    demo.addEventListener("click", () => void start("demo", true));
    position.addEventListener("input", () => {
        scrubbing = true;
        showPosition(Number(position.value), Number(position.max));
    });
    position.addEventListener("change", () => {
        if (engine && loaded) engine.sequencer.currentTime = Number(position.value);
        scrubbing = false;
    });
    position.addEventListener("blur", () => { scrubbing = false; });
    position.addEventListener("pointercancel", () => { scrubbing = false; });
    speed.addEventListener("change", () => {
        if (engine) engine.sequencer.playbackRate = Number(speed.value);
    });

    const names = ["C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B", "C"];
    names.forEach((name, index) => {
        const key = document.createElement("button");
        key.type = "button";
        key.textContent = name;
        key.setAttribute("aria-label", name + (index === 12 ? "5" : "4"));
        key.classList.toggle("sharp", name.includes("♯"));
        key.addEventListener("click", async () => {
            if (!engine) auditionStatus.textContent = "Loading General MIDI instruments…";
            try {
                const player = await getEngine();
                if (!loading) player.audition(Number(instrument.value), 60 + index);
                auditionStatus.textContent = "";
            } catch (error) {
                auditionStatus.textContent = error instanceof Error ? error.message : "Could not play the instrument.";
            }
        });
        keys.append(key);
    });
    updateControls();
}
