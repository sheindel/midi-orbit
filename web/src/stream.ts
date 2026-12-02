import { requiredElement } from "./dom.js";
import { parseMidi, type MidiEvent } from "./midi-file.js";

const uuid = "9f4d4662-d310-4bc5-a12b-10a55cae0005";
const command = { begin: 1, append: 2, arm: 3, end: 4, stop: 5 };
const stateNames = ["Idle", "Buffering", "Playing", "Refilling", "Complete", "Stopped"];
const status = requiredElement("#stream-status", HTMLElement);
const metrics = requiredElement("#stream-metrics", HTMLElement);
const file = requiredElement("#song-file", HTMLInputElement);
const prebuffer = requiredElement("#stream-prebuffer", HTMLSelectElement);
const start = requiredElement("#stream-start", HTMLButtonElement);
const pause = requiredElement("#stream-pause", HTMLButtonElement);
const stop = requiredElement("#stream-stop", HTMLButtonElement);

interface BufferStatus {
    state: number;
    eof: boolean;
    free: number;
    accepted: number;
    ahead: number;
    playhead: number;
    underruns: number;
    lateness: number;
}

interface Session {
    stop: boolean;
    pause: boolean;
}

const wait = (ms: number) => new Promise<void>(resolve => setTimeout(resolve, ms));

async function readBuffer(characteristic: BluetoothRemoteGATTCharacteristic): Promise<BufferStatus> {
    const data = await characteristic.readValue();
    if (data.byteLength !== 20) throw new Error("Unexpected stream status from the board.");
    return {
        state: data.getUint8(0), eof: Boolean(data.getUint8(1)), free: data.getUint16(2, true),
        accepted: data.getUint32(4, true), ahead: data.getUint32(8, true),
        playhead: data.getUint32(12, true), underruns: data.getUint16(16, true),
        lateness: data.getUint16(18, true),
    };
}

function eventBatch(events: readonly MidiEvent[], offset: number, count: number) {
    const bytes = new Uint8Array(5 + count * 7);
    const data = new DataView(bytes.buffer);
    bytes[0] = command.append;
    data.setUint32(1, offset, true);
    for (let i = 0; i < count; ++i) {
        const event = events[offset + i];
        data.setUint32(5 + i * 7, event.time, true);
        bytes.set(event.message, 9 + i * 7);
    }
    return bytes;
}

export function createStream() {
    let characteristic: BluetoothRemoteGATTCharacteristic | undefined;
    let session: Session | undefined;

    function updateButtons() {
        start.disabled = !characteristic || Boolean(session) || !file.files?.length;
        pause.disabled = !session || session.stop;
        pause.textContent = session?.pause ? "Resume sender" : "Pause sender";
        stop.disabled = !session || session.stop;
        prebuffer.disabled = Boolean(session);
    }

    function display(snapshot: BufferStatus, total: number, batch: number, rate: number, first: string) {
        const boardState = stateNames[snapshot.state] ?? "Unknown";
        status.textContent = boardState + (session?.pause ? " · sender paused" : "") +
            " · " + snapshot.accepted + " / " + total + " events sent";
        metrics.textContent = [
            "Playhead " + (snapshot.playhead / 1000).toFixed(2) + " s",
            "Buffered " + snapshot.ahead + " ms",
            snapshot.free + " slots free",
            snapshot.underruns + " underruns",
            "Worst scheduler delay " + (snapshot.lateness / 1000).toFixed(2) + " ms",
            "Up to " + batch + " events per write",
            rate ? rate.toFixed(1) + " events/s during writes" : "",
            first,
        ].filter(Boolean).join(" · ");
    }

    async function stream(target: BluetoothRemoteGATTCharacteristic, current: Session, selection: File) {
        if (selection.size > 2 * 1024 * 1024) throw new Error("Choose a MIDI file under 2 MB.");
        const { events, duration } = parseMidi(await selection.arrayBuffer(), 250000);
        const targetMs = Number(prebuffer.value);
        const begin = new Uint8Array(7);
        const header = new DataView(begin.buffer);
        begin[0] = command.begin;
        header.setUint32(1, duration, true);
        header.setUint16(5, targetMs, true);
        const send = (bytes: Uint8Array<ArrayBuffer>) => target.writeValueWithResponse(bytes);

        // Clear any previous session that survived a page reload.
        await send(Uint8Array.of(command.stop));
        if (current.stop) return;
        await send(begin);
        const started = performance.now();
        await send(Uint8Array.of(command.arm));

        let snapshot = await readBuffer(target);
        let batch = 16;
        let writeTime = 0;
        let wroteEvents = 0;
        let first = "";
        while (!current.stop && characteristic === target) {
            if (!first && (snapshot.state === 2 || snapshot.state === 3 || snapshot.state === 4)) {
                first = "Board playing observed after " + Math.round(performance.now() - started) + " ms";
            }
            display(snapshot, events.length, batch, writeTime ? 1000 * wroteEvents / writeTime : 0, first);
            if (snapshot.state === 4 || snapshot.state === 5) return;

            if (snapshot.accepted === events.length && !snapshot.eof) {
                const bytes = new Uint8Array(5);
                bytes[0] = command.end;
                new DataView(bytes.buffer).setUint32(1, events.length, true);
                await send(bytes);
            } else if (!current.pause && snapshot.accepted < events.length && snapshot.free &&
                (snapshot.state !== 2 || snapshot.ahead < targetMs * 2)) {
                let offset = snapshot.accepted;
                let credit = snapshot.free;
                // Poll after a bounded burst. Use only credit the board advertised.
                for (let writes = 0; writes < 4 && !current.pause && !current.stop && credit > 0 &&
                    offset < events.length; ++writes) {
                    if (characteristic !== target) return;
                    const count = Math.min(batch, credit, events.length - offset);
                    const before = performance.now();
                    try {
                        await send(eventBatch(events, offset, count));
                    } catch (error) {
                        if (count <= 2 || characteristic !== target) throw error;
                        // Smaller writes fit the default ATT MTU. Read back the offset in
                        // case the larger write was accepted before the transport reported an error.
                        batch = 2;
                        break;
                    }
                    writeTime += performance.now() - before;
                    wroteEvents += count;
                    offset += count;
                    credit -= count;
                    if (events[offset - 1].time / 1000 - snapshot.playhead >= targetMs * 2) break;
                }
            } else {
                await wait(150);
            }
            if (!current.stop && characteristic === target) snapshot = await readBuffer(target);
        }
        if (characteristic === target) {
            await send(Uint8Array.of(command.stop));
            snapshot = await readBuffer(target);
            display(snapshot, events.length, batch, writeTime ? 1000 * wroteEvents / writeTime : 0, first);
        }
    }

    file.addEventListener("change", updateButtons);
    start.addEventListener("click", async () => {
        const target = characteristic;
        const selection = file.files?.[0];
        if (!target || !selection || session) return;
        const current: Session = { stop: false, pause: false };
        session = current;
        status.textContent = "Preparing " + selection.name + "…";
        metrics.textContent = "";
        updateButtons();
        try {
            await stream(target, current, selection);
        } catch (error) {
            if (characteristic === target) {
                await target.writeValueWithResponse(Uint8Array.of(command.stop)).catch(() => undefined);
                status.textContent = error instanceof Error ? error.message : "Bluetooth streaming failed.";
            }
        } finally {
            if (session === current) session = undefined;
            updateButtons();
        }
    });
    pause.addEventListener("click", () => {
        if (session) session.pause = !session.pause;
        updateButtons();
    });
    stop.addEventListener("click", () => {
        if (session) session.stop = true;
        updateButtons();
    });

    return {
        async connect(service: BluetoothRemoteGATTService) {
            try {
                characteristic = await service.getCharacteristic(uuid);
                status.textContent = "Choose a MIDI file to stream.";
            } catch {
                characteristic = undefined;
                status.textContent = "Streaming requires the updated firmware.";
            }
            updateButtons();
        },
        disconnect() {
            if (session) session.stop = true;
            characteristic = undefined;
            session = undefined;
            status.textContent = "Connect Bluetooth to stream.";
            updateButtons();
        },
    };
}
