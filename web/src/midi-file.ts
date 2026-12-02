export type MidiMessage = readonly [status: number, data1: number, data2: number];

export interface MidiEvent {
    time: number;
    message: MidiMessage;
}

type TimelineItem = { tick: number; tempo: number } | { tick: number; message: MidiMessage };

const messageSize = (status: number) => (status >> 4 === 12 || status >> 4 === 13) ? 2 : 3;

export function parseMidi(buffer: ArrayBuffer, maxEvents = 2048) {
    const bytes = new Uint8Array(buffer);
    const data = new DataView(buffer);
    let end = bytes.length;
    let at = 0;
    const read = () => {
        if (at >= end) throw new Error("Unexpected end of MIDI file.");
        return bytes[at++];
    };
    const tag = () => String.fromCharCode(read(), read(), read(), read());
    const integer = (size: number) => {
        let value = 0;
        for (let i = 0; i < size; ++i) value = value * 256 + read();
        return value;
    };
    const variable = () => {
        let value = 0;
        for (let i = 0; i < 4; ++i) {
            const byte = read();
            value = value * 128 + (byte & 127);
            if (!(byte & 128)) return value;
        }
        throw new Error("Invalid MIDI variable-length number.");
    };
    const skip = (count: number) => {
        if (at + count > end) throw new Error("Invalid MIDI chunk length.");
        at += count;
    };
    if (tag() !== "MThd") throw new Error("Choose a Standard MIDI File (.mid).");
    const headerSize = integer(4);
    if (headerSize < 6) throw new Error("Invalid MIDI header.");
    const format = integer(2);
    const tracks = integer(2);
    const division = integer(2);
    if (format > 1 || !tracks || (format === 0 && tracks !== 1) || !division || division >= 32768) {
        throw new Error("Use a format 0 or 1 MIDI file with musical tick timing.");
    }
    skip(headerSize - 6);

    const timeline: TimelineItem[] = [];
    let lastTick = 0;
    let eventCount = 0;
    for (let track = 0; track < tracks; ++track) {
        if (tag() !== "MTrk") throw new Error("Missing MIDI track.");
        const size = integer(4);
        end = at + size;
        if (end > data.byteLength) throw new Error("Incomplete MIDI track.");
        let tick = 0;
        let running = 0;
        while (at < end) {
            tick += variable();
            let status = read();
            if (status < 128) {
                if (!running) throw new Error("Invalid MIDI running status.");
                --at;
                status = running;
            }
            if (status === 255) {
                const type = read();
                const length = variable();
                if (type === 81 && length === 3) {
                    const tempo = integer(3);
                    if (!tempo) throw new Error("Invalid MIDI tempo.");
                    timeline.push({ tick, tempo });
                } else {
                    skip(length);
                }
                if (type === 47) break;
            } else if (status === 0xf0 || status === 0xf7) {
                running = 0;
                skip(variable());
            } else if (status < 0xf0) {
                running = status;
                const message: MidiMessage = [status, read(), messageSize(status) === 3 ? read() : 0];
                if (message[1] >= 128 || message[2] >= 128) throw new Error("Invalid MIDI message data.");
                if (++eventCount > maxEvents) throw new Error("This song exceeds the " + maxEvents + "-event limit.");
                timeline.push({ tick, message });
            } else {
                throw new Error("Unsupported MIDI track event.");
            }
        }
        lastTick = Math.max(lastTick, tick);
        at = end;
        end = bytes.length;
    }
    if (!eventCount) throw new Error("This song contains no MIDI channel events.");

    timeline.sort((a, b) => a.tick - b.tick);
    let time = 0;
    let tick = 0;
    let tempo = 500000;
    const events: MidiEvent[] = [];
    for (const item of timeline) {
        time += (item.tick - tick) * tempo / division;
        tick = item.tick;
        if ("tempo" in item) tempo = item.tempo;
        else events.push({ time: Math.round(time), message: item.message });
    }
    const duration = Math.max(1, Math.round(time + (lastTick - tick) * tempo / division));
    if (duration > 0xffffffff) throw new Error("The song is too long for the ESP32.");
    return { events, duration };
}

function appendDelta(bytes: number[], delta: number) {
    const encoded = [delta & 127];
    while ((delta >>= 7) > 0) encoded.unshift((delta & 127) | 128);
    bytes.push(...encoded);
}

export function encodeTake(events: readonly MidiEvent[], duration: number) {
    // 1000 ticks per one-second quarter note gives millisecond timestamps.
    const track = [0, 0xff, 0x51, 3, 0x0f, 0x42, 0x40];
    let tick = 0;
    const channels = new Set<number>();
    for (const { time, message } of events) {
        const next = Math.round(time / 1000);
        appendDelta(track, next - tick);
        track.push(...message.slice(0, messageSize(message[0])));
        tick = next;
        channels.add(message[0] & 15);
    }
    const length = Math.max(tick, Math.round(duration / 1000));
    for (const channel of channels) {
        appendDelta(track, length - tick);
        track.push(0xb0 | channel, 64, 0, 0, 0xb0 | channel, 123, 0);
        tick = length;
    }
    appendDelta(track, length - tick);
    track.push(0xff, 0x2f, 0);
    return Uint8Array.from([
        77, 84, 104, 100, 0, 0, 0, 6, 0, 0, 0, 1, 3, 232,
        77, 84, 114, 107, track.length >>> 24, track.length >>> 16 & 255,
        track.length >>> 8 & 255, track.length & 255, ...track,
    ]);
}
