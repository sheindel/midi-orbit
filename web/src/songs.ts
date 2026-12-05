import { requiredElement } from "./dom.js";
import { encodeTake, parseMidi, type MidiEvent } from "./midi-file.js";

const characteristicId = "9f4d4662-d310-4bc5-a12b-10a55cae0004";
const command = { begin: 1, append: 2, commit: 3, play: 4, stop: 5, record: 6, finish: 7, chunk: 8, testLed: 9, rgb: 10, pattern: 11, display: 12, looper: 13, clearDisplay: 14 };
const button = (name: string) => requiredElement("#song-" + name, HTMLButtonElement);
const status = requiredElement("#songs-status", HTMLElement);
const timing = requiredElement("#song-timing", HTMLElement);
const file = requiredElement("#song-file", HTMLInputElement);
const takeStatus = requiredElement("#take-status", HTMLElement);
const displayControls = requiredElement("#display-controls", HTMLFieldSetElement);
const scene = requiredElement("#display-scene", HTMLSelectElement);
const showScene = requiredElement("#display-apply", HTMLButtonElement);
const clearDisplay = requiredElement("#display-clear", HTMLButtonElement);
const loopControls = requiredElement("#display-loop-controls", HTMLElement);
const displayStatus = requiredElement("#display-status", HTMLElement);

interface BoardStatus {
    recording: boolean;
    ledTest: boolean;
    rgb: boolean;
    patterns: boolean;
    morePatterns: boolean;
    display: boolean;
    truncated: boolean;
    count: number;
    duration: number;
    uploaded: number;
    lateness: number;
    generation: number;
}
type WriteCommand = (values: ArrayLike<number>) => Promise<void>;

export function createSongs() {
    let characteristic: BluetoothRemoteGATTCharacteristic | undefined;
    let busy = false;
    let state: BoardStatus | undefined;
    let pendingStart: { at: number; waitForRelease: boolean } | undefined;
    let playbackTiming = "";
    let sounding = false;

    function controls() {
        const unavailable = !characteristic || busy;
        for (const name of ["play", "stop", "record", "refresh"]) button(name).disabled = unavailable;
        displayControls.disabled = unavailable || !state?.display;
        showScene.disabled = !scene.value;
        loopControls.hidden = scene.value !== "20";
        button("upload").disabled = unavailable || !file.files?.length;
        button("download").disabled = unavailable || !state?.count || state.recording;
        button("record").textContent = state?.recording ? "Finish recording" : "Record";
        takeStatus.textContent = state?.recording ? "Recording live input on the ESP32."
            : state?.count ? state.count + " events recorded." + (state.truncated ? " Recording reached the board limit." : "")
            : "";
    }

    async function readStatus(target: BluetoothRemoteGATTCharacteristic): Promise<BoardStatus> {
        const data = await target.readValue();
        if (data.byteLength !== 16 || data.getUint8(0) !== 0) throw new Error("Unexpected board status.");
        if (characteristic !== target) throw new Error("Bluetooth disconnected.");
        const flags = data.getUint8(1);
        state = {
            recording: Boolean(flags & 1),
            ledTest: Boolean(flags & 4), rgb: Boolean(flags & 8), patterns: Boolean(flags & 16), morePatterns: Boolean(flags & 32), display: Boolean(flags & 64), truncated: Boolean(flags & 2),
            count: data.getUint16(2, true), duration: data.getUint32(4, true),
            uploaded: data.getUint16(8, true), lateness: data.getUint32(10, true), generation: data.getUint16(14, true),
        };
        timing.textContent = [playbackTiming, state.lateness ?
            "Worst ESP32 scheduling delay so far: " + (state.lateness / 1000).toFixed(2) + " ms." : ""]
            .filter(Boolean).join(" ");
        controls();
        return state;
    }

    async function run(action: (target: BluetoothRemoteGATTCharacteristic, write: WriteCommand) => Promise<unknown>, feedback = status) {
        const target = characteristic;
        if (!target || busy) return;
        busy = true;
        controls();
        try {
            await action(target, values => {
                if (characteristic !== target) throw new Error("Bluetooth disconnected.");
                return target.writeValueWithResponse(Uint8Array.from(values));
            });
        } catch (error) {
            if (characteristic === target) feedback.textContent = error instanceof Error ? error.message : "Bluetooth operation failed.";
        } finally {
            if (characteristic === target) {
                busy = false;
                controls();
            }
        }
    }

    file.addEventListener("change", controls);
    button("refresh").addEventListener("click", () => run(async target => {
        const state = await readStatus(target);
        status.textContent = state.uploaded ? state.uploaded + " song events loaded on the board." : "The built-in demo is ready.";
    }));

    button("upload").addEventListener("click", () => run(async (target, write) => {
        const selection = file.files?.[0];
        if (!selection) throw new Error("Choose a MIDI file first.");
        if (selection.size > 2 * 1024 * 1024) throw new Error("Choose a MIDI file under 2 MB.");
        const { events, duration } = parseMidi(await selection.arrayBuffer());
        const header = new Uint8Array(7);
        header[0] = command.begin;
        const start = new DataView(header.buffer);
        start.setUint16(1, events.length, true);
        start.setUint32(3, duration, true);
        const started = performance.now();
        await write(header);
        for (let i = 0; i < events.length; i += 2) {
            const count = Math.min(events.length - i, 2);
            const bytes = new Uint8Array(1 + count * 7);
            bytes[0] = command.append;
            const view = new DataView(bytes.buffer);
            for (let n = 0; n < count; ++n) {
                const event = events[i + n];
                view.setUint32(1 + n * 7, event.time, true);
                bytes.set(event.message, 5 + n * 7);
            }
            await write(bytes);
            if (i % 16 === 0) status.textContent = "Uploading " + (i + count) + " / " + events.length + " events…";
        }
        await write([command.commit]);
        const seconds = (performance.now() - started) / 1000;
        await readStatus(target);
        status.textContent = selection.name + " · " + events.length + " events uploaded in " + seconds.toFixed(2) + " s.";
    }));

    button("play").addEventListener("click", () => run(async (target, write) => {
        const request = { at: performance.now(), waitForRelease: sounding };
        pendingStart = request;
        playbackTiming = "";
        timing.textContent = "";
        try {
            await write([command.play]);
        } catch (error) {
            pendingStart = undefined;
            throw error;
        }
        status.textContent = "Play requested. The ESP32 schedules notes on its own clock.";
        // Check the timing report after playback has started. Refresh can read the final peak.
        setTimeout(() => {
            if (characteristic === target && !busy) run(readStatus);
        }, 1200);
    }));

    button("stop").addEventListener("click", () => run(async (target, write) => {
        pendingStart = undefined;
        await write([command.stop]);
        await readStatus(target);
        status.textContent = "Playback stopped.";
    }));

    button("record").addEventListener("click", () => run(async (target, write) => {
        const state = await readStatus(target);
        await write([state.recording ? command.finish : command.record]);
        await readStatus(target);
    }));

    button("download").addEventListener("click", () => run(async (target, write) => {
        const { count, duration, recording, generation } = await readStatus(target);
        if (!count || recording) throw new Error("Finish a recording with at least one MIDI event first.");
        const events: MidiEvent[] = [];
        for (let offset = 0; offset < count; offset += 2) {
            await write([command.chunk, offset & 255, offset >> 8, generation & 255, generation >> 8]);
            const data = await target.readValue();
            const expected = Math.min(count - offset, 2);
            if (data.getUint8(0) !== 1 || data.byteLength !== 1 + expected * 7) {
                throw new Error("The recording changed during download. Refresh board status and try again.");
            }
            for (let i = 1; i < data.byteLength; i += 7) {
                events.push({
                    time: data.getUint32(i, true),
                    message: [data.getUint8(i + 4), data.getUint8(i + 5), data.getUint8(i + 6)],
                });
            }
            if (offset % 16 === 0) takeStatus.textContent = "Downloading " + events.length + " / " + count + " events…";
        }
        const blob = new Blob([encodeTake(events, duration)], { type: "audio/midi" });
        const url = URL.createObjectURL(blob);
        const link = document.createElement("a");
        link.href = url;
        link.download = "midi-orbit-take.mid";
        link.click();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
        status.textContent = "Downloaded " + events.length + " MIDI events.";
    }));

    async function writeLighting(packet: Uint8Array<ArrayBuffer>) {
        const target = characteristic;
        if (!target || !state?.ledTest) throw new Error("Reconnect Bluetooth to control the LEDs.");
        if (busy) throw new Error("Wait for the current song operation to finish.");
        busy = true;
        controls();
        try {
            await target.writeValueWithResponse(packet);
        } catch {
            throw new Error("Lighting command failed. Check the Launchkey USB connection and try again.");
        } finally {
            if (characteristic === target) {
                busy = false;
                controls();
            }
        }
    }

    scene.addEventListener("change", controls);
    showScene.addEventListener("click", () => {
        if (!state?.display || !scene.value) return;
        const name = scene.selectedOptions[0].text;
        void run(async (target, write) => {
            await write([command.display, Number(scene.value)]);
            if (target === characteristic) displayStatus.textContent = name + " selected on the board.";
        }, displayStatus);
    });
    clearDisplay.addEventListener("click", () => {
        if (!state?.display) return;
        void run(async (target, write) => {
            await write([command.clearDisplay]);
            if (target === characteristic) displayStatus.textContent = "Visual history cleared.";
        }, displayStatus);
    });

    for (const [name, mode] of [["record", 1], ["toggle", 0]] as const) {
        requiredElement("#display-loop-" + name, HTMLButtonElement).addEventListener("click", () => {
            if (!state?.display) return;
            void run(async (target, write) => {
                await write([command.looper, mode]);
                if (target === characteristic) displayStatus.textContent =
                    mode ? "Record requested. Check the board’s looper." : "Loop action sent to the board.";
            }, displayStatus);
        });
    }

    return {
        async connect(service: BluetoothRemoteGATTService) {
            try {
                characteristic = await service.getCharacteristic(characteristicId);
                const state = await readStatus(characteristic);
                status.textContent = state.uploaded ? state.uploaded + " song events loaded on the board." : "The built-in demo is ready.";
            } catch {
                characteristic = undefined;
                state = undefined;
                status.textContent = "Song transfer requires the updated MIDI Orbit firmware.";
            }
            displayStatus.textContent = state?.display ? "Choose a scene to show on the board."
                : "Update the board firmware to control the display.";
            controls();
            return { ledTest: state?.ledTest === true, rgb: state?.rgb === true, patterns: state?.patterns === true,
                morePatterns: state?.morePatterns === true, screenColors: state?.display === true };
        },
        testLed(button: number, rgb?: readonly [number, number, number]) {
            if (rgb && !state?.rgb) throw new Error("Update the ESP32 firmware to use RGB controls.");
            return writeLighting(rgb ? Uint8Array.of(command.rgb, button, ...rgb)
                : Uint8Array.of(command.testLed, button));
        },
        setLightPattern(mode: number) {
            if (!state?.patterns) throw new Error("Update the ESP32 firmware to use lighting patterns.");
            return writeLighting(Uint8Array.of(command.pattern, mode));
        },
        disconnect() {
            characteristic = undefined;
            state = undefined;
            pendingStart = undefined;
            playbackTiming = "";
            timing.textContent = "";
            busy = sounding = false;
            status.textContent = "Connect Bluetooth to upload or record.";
            displayStatus.textContent = "Connect Bluetooth to control the display.";
            controls();
        },
        notes(notes: ReadonlyMap<number, number>) {
            sounding = Boolean(notes.size);
            if (!pendingStart) return;
            if (!sounding) pendingStart.waitForRelease = false;
            else if (!pendingStart.waitForRelease) {
                playbackTiming = "Play to first note in browser: " +
                    Math.round(performance.now() - pendingStart.at) + " ms (includes any opening silence).";
                pendingStart = undefined;
                timing.textContent = playbackTiming;
            }
        },
    };
}
