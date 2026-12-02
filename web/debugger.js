const traceId = "9f4d4662-d310-4bc5-a12b-10a55cae0003";
const noteNames = ["C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B"];
const nameOf = note => noteNames[note % 12] + (Math.floor(note / 12) - 1);
const blackPitches = new Set([1, 3, 6, 8, 10]);
const historyLimit = 300;

export function describePacket([header, status, number, value]) {
    const cin = header & 15;
    if (cin >= 4 && cin <= 7 && (cin !== 5 || status === 0xf7)) return "SysEx";
    const kind = status >> 4;
    const channel = (status & 15) + 1;
    const prefix = "Ch " + channel + " · ";
    switch (kind) {
    case 8: return prefix + "Note off " + nameOf(number);
    case 9: return prefix + (value ? "Note on " : "Note off ") + nameOf(number) + (value ? " vel " + value : "");
    case 10: return prefix + "Poly pressure " + nameOf(number) + " = " + value;
    case 11: return prefix + "CC " + number + " = " + value;
    case 12: return prefix + "Program " + number;
    case 13: return prefix + "Channel pressure " + number;
    case 14: return prefix + "Pitch bend " + (((value << 7) | number) - 8192);
    case 15:
        return ({ 0xf1: "Time code", 0xf2: "Song position", 0xf3: "Song select", 0xf6: "Tune request",
            0xf8: "Clock", 0xfa: "Start", 0xfb: "Continue", 0xfc: "Stop", 0xfe: "Active sensing",
            0xff: "Reset" })[status] || "System message";
    default: return "USB-MIDI event (CIN " + cin + ")";
    }
}

function add(parent, type, className, text) {
    const element = document.createElement(type);
    element.className = className;
    if (text) element.textContent = text;
    parent.append(element);
    return element;
}

export function createDebugger() {
    const keys = new Map();
    const pads = new Map();
    const buttons = new Map();
    const wheels = [];
    const faders = [];
    const knobs = [];
    const activeNotes = [new Map(), new Map()];
    const keysElement = document.querySelector("#keys");
    let white = 0;
    for (let note = 36; note <= 84; ++note) {
        const black = blackPitches.has(note % 12);
        const key = add(keysElement, "span", black ? "key black" : "key");
        key.title = nameOf(note);
        if (black) key.style.setProperty("--position", (white / 29 * 100) + "%");
        else ++white;
        keys.set(note, key);
    }
    for (const label of ["Pitch", "Mod"]) {
        const wheel = add(document.querySelector("#wheel-bank"), "div", "control wheel", label);
        wheels.push(add(wheel, "span", ""));
    }
    for (let index = 0; index < 9; ++index) {
        const fader = add(document.querySelector("#faders"), "div", "control");
        const slot = add(fader, "div", "slot");
        add(slot, "span", "cap");
        add(fader, "span", "", index === 8 ? "M" : index + 1);
        fader.title = index === 8 ? "Master fader" : "Fader " + (index + 1);
        faders.push(slot);
        const button = add(fader, "div", "surface-button fader-button");
        button.title = "Fader button " + (index + 1);
        buttons.set(51 + index, button);
    }
    for (let index = 0; index < 8; ++index) {
        const knob = add(document.querySelector("#knobs"), "span", "dial");
        knob.title = "Knob " + (index + 1);
        knobs.push(knob);
    }
    for (const note of [...Array.from({length: 8}, (_, i) => 44 + i), ...Array.from({length: 8}, (_, i) => 36 + i)]) {
        const pad = add(document.querySelector("#pads"), "span", "pad");
        pad.title = "Pad note " + note;
        pads.set(note, pad);
    }
    for (const [cc, label] of [[103, "Track ‹"], [102, "Track ›"], [104, "Upper"], [105, "Lower"],
        [112, "Rewind"], [113, "Forward"], [114, "Stop"], [115, "Play"], [116, "Loop"], [117, "Record"]]) {
        buttons.set(cc, add(document.querySelector("#button-bank"), "span", "control surface-button", label));
    }

    const traceStatus = document.querySelector("#trace-status");
    const count = document.querySelector("#trace-count");
    const direction = document.querySelector("#trace-direction");
    const pause = document.querySelector("#trace-pause");
    const rows = document.querySelector("#trace-rows");
    const keyboardNotes = document.querySelector("#keyboard-notes");
    const links = [...document.querySelectorAll(".views a")];
    const records = [];
    let view;
    let paused = false;
    let previousSequence;
    let skipped = 0;
    let received = 0;
    let pendingRender = false;
    let characteristic;
    let listening = false;
    let subscription = Promise.resolve();

    function renderTrace() {
        if (pendingRender) return;
        pendingRender = true;
        setTimeout(() => {
            pendingRender = false;
            if (view !== "raw-midi") return;
            const visible = records.filter(record => direction.value === "all" || record.direction === direction.value);
            const fragment = document.createDocumentFragment();
            for (const record of visible.slice().reverse()) {
                const row = add(fragment, "tr", "");
                for (const text of [record.time, record.direction.toUpperCase(), record.cable, record.hex, record.message]) {
                    add(row, "td", "", String(text));
                }
            }
            rows.replaceChildren(fragment);
            count.textContent = received + " packets · showing " + visible.length +
                (skipped ? " · " + skipped + " missing in sequence" : "");
        }, 100);
    }

    function packetActivity(output, packet) {
        const [header, status, number, value] = packet;
        const kind = status >> 4;
        if (output && (header >> 4) === 1 && status === 0x9f) {
            pads.get(number)?.toggleAttribute("data-lit", Boolean(value));
        } else if (output && (header >> 4) === 1 && status === 0xbf) {
            buttons.get(number)?.toggleAttribute("data-lit", Boolean(value));
        } else if (!output && kind === 11) {
            buttons.get(number)?.toggleAttribute("data-pressed", Boolean(value));
        } else if (!output && (status & 15) === 9 && (kind === 8 || kind === 9)) {
            pads.get(number)?.toggleAttribute("data-pressed", kind === 9 && Boolean(value));
        }
    }

    function receive(event) {
        const data = event.target.value;
        if (data.byteLength % 10) return;
        for (let offset = 0; offset < data.byteLength; offset += 10) {
            const sequence = data.getUint8(offset);
            if (previousSequence !== undefined) skipped += (sequence - previousSequence - 1) & 255;
            previousSequence = sequence;
            const output = data.getUint8(offset + 1) === 1;
            const packet = Array.from({ length: 4 }, (_, i) => data.getUint8(offset + 6 + i));
            packetActivity(output, packet);
            if (view !== "raw-midi" || paused) continue;
            records.push({
                direction: output ? "out" : "in",
                time: (data.getUint32(offset + 2, true) / 1000).toFixed(3),
                cable: packet[0] >> 4,
                hex: packet.map(byte => byte.toString(16).padStart(2, "0").toUpperCase()).join(" "),
                message: describePacket(packet),
            });
            ++received;
        }
        if (records.length > historyLimit) records.splice(0, records.length - historyLimit);
        renderTrace();
    }

    function setSubscription() {
        const target = characteristic;
        subscription = subscription.then(async () => {
            if (!target || target !== characteristic) return;
            const wanted = view === "keyboard" || (view === "raw-midi" && !paused);
            if (wanted !== listening) {
                if (wanted) {
                    previousSequence = undefined;
                    await target.startNotifications();
                } else {
                    await target.stopNotifications();
                }
                if (target !== characteristic) return;
                listening = wanted;
            }
            traceStatus.textContent = paused ? "Capture paused." : "Capturing USB packets as they arrive.";
        }).catch(() => {
            if (target === characteristic) traceStatus.textContent = "Could not start the raw MIDI stream. Try reconnecting.";
        });
    }

    function updateView() {
        const requested = location.hash.slice(1);
        view = ["mixer", "songs", "keyboard", "raw-midi"].includes(requested) ? requested : "mixer";
        for (const link of links) {
            const selected = link.hash === "#" + view;
            document.querySelector(link.hash + "-view").hidden = !selected;
            if (selected) link.setAttribute("aria-current", "page");
            else link.removeAttribute("aria-current");
        }
        setSubscription();
        renderTrace();
    }

    addEventListener("hashchange", updateView);
    direction.addEventListener("change", renderTrace);
    pause.addEventListener("click", () => {
        paused = !paused;
        pause.textContent = paused ? "Resume" : "Pause";
        pause.setAttribute("aria-pressed", String(paused));
        setSubscription();
    });
    document.querySelector("#trace-clear").addEventListener("click", () => {
        records.length = 0;
        received = skipped = 0;
        renderTrace();
    });
    updateView();

    return {
        async connect(service) {
            try {
                const value = await service.getCharacteristic(traceId);
                characteristic = value;
                value.addEventListener("characteristicvaluechanged", receive);
                setSubscription();
            } catch {
                traceStatus.textContent = "Raw capture requires the debugger firmware on your ESP32.";
            }
        },
        disconnect() {
            characteristic?.removeEventListener("characteristicvaluechanged", receive);
            characteristic = undefined;
            listening = false;
            previousSequence = undefined;
            traceStatus.textContent = "Connect Bluetooth to start capturing.";
            for (const element of [...buttons.values(), ...pads.values()]) {
                element.removeAttribute("data-pressed");
                element.removeAttribute("data-lit");
            }
        },
        notes(track, notes) {
            activeNotes[track] = notes;
            for (const [note, key] of keys) {
                const live = activeNotes[0].has(note);
                const song = activeNotes[1].has(note);
                const state = live && song ? "both" : live ? "live" : song ? "song" : "";
                if (state && key.dataset.active !== state) key.dataset.active = state;
                if (!state && key.dataset.active) delete key.dataset.active;
            }
            const names = [...new Set([...activeNotes[0].keys(), ...activeNotes[1].keys()])]
                .sort((a, b) => a - b).map(nameOf).join(" · ");
            const text = names || "No notes sounding";
            if (keyboardNotes.textContent !== text) keyboardNotes.textContent = text;
        },
        controls(data, extended) {
            const setLevel = (element, value) => {
                if (value < 128) element.style.setProperty("--level", value / 127 * 100 + "%");
            };
            const setKnob = (element, value) => {
                if (value < 128) element.style.setProperty("--angle", (-135 + 270 * value / 127) + "deg");
            };
            if (extended) {
                for (let i = 0; i < 6; ++i) {
                    setLevel(faders[i + 2], data.getUint8(i + 1));
                    setKnob(knobs[i + 2], data.getUint8(i + 7));
                }
            } else {
                const pitch = (data.getUint8(2) << 7) | data.getUint8(1);
                setLevel(wheels[0], Math.round(pitch * 127 / 16383));
                setLevel(wheels[1], data.getUint8(3));
                for (const [fader, offset] of [[0, 4], [1, 5], [8, 6]]) setLevel(faders[fader], data.getUint8(offset));
                for (let i = 0; i < 2; ++i) setKnob(knobs[i], data.getUint8(i + 7));
            }
        },
    };
}
