import { requiredElement } from "./dom.js";

type UsbMidiPacket = readonly [header: number, status: number, data1: number, data2: number];

interface TraceRecord {
    direction: "in" | "out";
    time: string;
    cable: number;
    hex: string;
    message: string;
}

const systemMessages: Partial<Record<number, string>> = {
    0xf1: "Time code", 0xf2: "Song position", 0xf3: "Song select", 0xf6: "Tune request",
    0xf8: "Clock", 0xfa: "Start", 0xfb: "Continue", 0xfc: "Stop", 0xfe: "Active sensing", 0xff: "Reset",
};

const traceId = "9f4d4662-d310-4bc5-a12b-10a55cae0003";
const noteNames = ["C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B"];
const nameOf = (note: number) => noteNames[note % 12] + (Math.floor(note / 12) - 1);
const blackPitches = new Set([1, 3, 6, 8, 10]);
const historyLimit = 300;

export function describePacket([header, status, number, value]: UsbMidiPacket) {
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
        return systemMessages[status] || "System message";
    default: return "USB-MIDI event (CIN " + cin + ")";
    }
}

function add<K extends keyof HTMLElementTagNameMap>(
    parent: ParentNode, type: K, className: string, text?: string | number,
) {
    const element = document.createElement(type);
    element.className = className;
    if (text !== undefined) element.textContent = String(text);
    parent.append(element);
    return element;
}

export function createDebugger() {
    const keys = new Map<number, HTMLSpanElement>();
    const pads = new Map<number, HTMLButtonElement>();
    const buttons = new Map<number, HTMLElement>();
    const wheels: HTMLSpanElement[] = [];
    const faders: HTMLDivElement[] = [];
    const knobs: HTMLSpanElement[] = [];
    const activeNotes: ReadonlyMap<number, number>[] = [new Map(), new Map()];
    const keysElement = requiredElement("#keys", HTMLElement);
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
        const wheel = add(requiredElement("#wheel-bank", HTMLElement), "div", "control wheel", label);
        wheels.push(add(wheel, "span", ""));
    }
    for (let index = 0; index < 9; ++index) {
        const fader = add(requiredElement("#faders", HTMLElement), "div", "control");
        const slot = add(fader, "div", "slot");
        add(slot, "span", "cap");
        add(fader, "span", "", index === 8 ? "M" : index + 1);
        fader.title = index === 8 ? "Master fader" : "Fader " + (index + 1);
        faders.push(slot);
        const button = add(fader, "div", "surface-button fader-button");
        button.title = index === 8 ? "Mute/Solo" : "Fader button " + (index + 1);
        buttons.set(51 + index, button);
    }
    for (let index = 0; index < 8; ++index) {
        const knob = add(requiredElement("#knobs", HTMLElement), "span", "dial");
        knob.title = "Knob " + (index + 1);
        knobs.push(knob);
    }
    const padNotes = [40, 41, 42, 43, 48, 49, 50, 51, 36, 37, 38, 39, 44, 45, 46, 47];
    for (const note of padNotes) {
        const pad = add(requiredElement("#pads", HTMLElement), "button", "pad");
        pad.type = "button";
        const index = pads.size;
        pad.title = (index < 8 ? "Top" : "Bottom") + " pad " + (index % 8 + 1);
        pad.setAttribute("aria-label", pad.title);
        pads.set(note, pad);
    }
    for (const [cc, label] of [[103, "Track ‹"], [102, "Track ›"], [104, "Upper"], [105, "Lower"],
        [112, "Rewind"], [113, "Forward"], [114, "Stop"], [115, "Play"], [116, "Loop"], [117, "Record"]] as const) {
        const bank = requiredElement("#button-bank", HTMLElement);
        if (cc === 104 || cc === 105) {
            const round = add(bank, "button", "control surface-button", label);
            round.type = "button";
            round.setAttribute("aria-label", label + " round pad");
            buttons.set(cc, round);
        } else {
            buttons.set(cc, add(bank, "span", "control surface-button", label));
        }
    }

    const traceStatus = requiredElement("#trace-status", HTMLElement);
    const count = requiredElement("#trace-count", HTMLElement);
    const direction = requiredElement("#trace-direction", HTMLSelectElement);
    const pause = requiredElement("#trace-pause", HTMLButtonElement);
    const rows = requiredElement("#trace-rows", HTMLTableSectionElement);
    const keyboardNotes = requiredElement("#keyboard-notes", HTMLElement);
    const links = [...document.querySelectorAll<HTMLAnchorElement>(".views a")];
    const records: TraceRecord[] = [];
    let view = "mixer";
    let paused = false;
    let previousSequence: number | undefined;
    let skipped = 0;
    let received = 0;
    let pendingRender = false;
    let characteristic: BluetoothRemoteGATTCharacteristic | undefined;
    let listening = false;
    let subscription = Promise.resolve();

    const queryButton = requiredElement("#incontrol-query", HTMLButtonElement);
    const queryStatus = requiredElement("#incontrol-status", HTMLElement);
    const inControlStatusNote = 11;
    let queryTimeout: ReturnType<typeof setTimeout> | undefined;

    const ledStatus = requiredElement("#led-test-status", HTMLElement);
    const ledButtons = [...document.querySelectorAll<HTMLButtonElement>("#led-test button")];
    type LedCommand = (button: number, rgb?: readonly [number, number, number]) => Promise<void>;
    let ledTest: LedCommand | undefined;
    let rgbSupported = false;
    let padsInControl = false;
    let connection: BluetoothRemoteGATTService | undefined;

    const rgbForm = requiredElement("#rgb-lighting", HTMLFormElement);
    const rgbFields = requiredElement("#rgb-lighting fieldset", HTMLFieldSetElement);
    const rgbTarget = requiredElement("#rgb-target", HTMLSelectElement);
    const rgbEffect = requiredElement("#rgb-effect", HTMLSelectElement);
    const rgbColor = requiredElement("#rgb-color", HTMLSelectElement);
    const rgbBase = requiredElement("#rgb-base", HTMLSelectElement);
    const rgbStatus = requiredElement("#rgb-status", HTMLElement);
    const rgbTargets = new Map<number, HTMLElement>([...pads, [104, buttons.get(104)!], [105, buttons.get(105)!]]);
    const ledPalette = [
        [5, "Red", "#ff4545"], [64, "Green", "#4fda64"],
        [45, "Blue", "#4f86ff"], [3, "White", "#ffffff"],
    ] as const;
    const dimColors: Partial<Record<number, string>> = {
        6: "#822727", 22: "#207d3c", 23: "#143c26", 46: "#234a95", 47: "#202f5d",
    };
    for (const [index, [number, element]] of [...rgbTargets].entries()) {
        const label = index < 16 ? element.title : element.getAttribute("aria-label")!;
        add(rgbTarget, "option", "", label).value = String(number);
        element.addEventListener("click", () => {
            rgbTarget.value = String(number);
            markRgbSelection();
        });
    }
    for (const [value, label] of ledPalette) {
        add(rgbColor, "option", "", label).value = String(value);
        add(rgbBase, "option", "", label).value = String(value);
    }
    add(rgbBase, "option", "", "Off").value = "0";
    rgbBase.value = "0";

    function markRgbSelection() {
        for (const [number, element] of rgbTargets) {
            element.setAttribute("aria-pressed", String(number === Number(rgbTarget.value)));
        }
    }

    function updateRgbEffect() {
        requiredElement("#rgb-base-label", HTMLElement).hidden = rgbEffect.value !== "1";
        requiredElement("#rgb-color-label", HTMLElement).hidden = rgbEffect.value === "3";
    }

    rgbTarget.addEventListener("change", markRgbSelection);
    rgbEffect.addEventListener("change", updateRgbEffect);
    markRgbSelection();
    rgbForm.addEventListener("submit", async event => {
        event.preventDefault();
        const target = ledTest;
        if (!target || !rgbSupported || rgbFields.disabled) return;
        if (padsInControl) {
            rgbStatus.textContent = "Turn pad InControl off and read the keyboard status again.";
            return;
        }
        const label = rgbTarget.selectedOptions[0].text;
        rgbFields.disabled = true;
        try {
            await target(Number(rgbTarget.value), [Number(rgbEffect.value), Number(rgbColor.value), Number(rgbBase.value)]);
            if (target === ledTest) rgbStatus.textContent = label + " command queued. Check the physical LED.";
        } catch (error) {
            if (target === ledTest) rgbStatus.textContent = error instanceof Error ? error.message : "Lighting command failed.";
        } finally {
            if (target === ledTest) rgbFields.disabled = false;
        }
    });

    const patternForm = requiredElement("#key-light-pattern", HTMLFormElement);
    const patternFields = requiredElement("#key-light-pattern fieldset", HTMLFieldSetElement);
    const patternMode = requiredElement("#key-light-mode", HTMLSelectElement);
    const patternStatus = requiredElement("#key-light-status", HTMLElement);
    let setPattern: ((mode: number) => Promise<void>) | undefined;

    patternForm.addEventListener("submit", async event => {
        event.preventDefault();
        const target = setPattern;
        if (!target || patternFields.disabled) return;
        if (padsInControl && patternMode.value !== "3") {
            patternStatus.textContent = "Turn pad InControl off and read the keyboard status again.";
            return;
        }
        const name = patternMode.selectedOptions[0].text;
        patternFields.disabled = true;
        try {
            await target(Number(patternMode.value));
            if (target === setPattern) {
                patternStatus.textContent = name === "Off" ? "Key lighting off."
                    : name === "Step sequencer" ? "Step sequencer running. Tap the physical pads to program the loop."
                    : name + " selected. Play the keys to try it.";
            }
        } catch (error) {
            if (target === setPattern) patternStatus.textContent = error instanceof Error ? error.message : "Could not set the pattern.";
        } finally {
            if (target === setPattern) patternFields.disabled = false;
        }
    });

    function setLedButtonsEnabled(enabled: boolean) {
        for (const button of ledButtons) button.disabled = !enabled;
    }

    for (const button of ledButtons) {
        button.addEventListener("click", async () => {
            const target = ledTest;
            if (!target) return;
            setLedButtonsEnabled(false);
            try {
                await target(Number(button.dataset.cc));
                if (target === ledTest) ledStatus.textContent = button.textContent + " requested. Check the physical LED.";
            } catch (error) {
                if (target === ledTest) ledStatus.textContent = error instanceof Error ? error.message : "LED test failed.";
            } finally {
                if (target === ledTest) setLedButtonsEnabled(true);
            }
        });
    }

    function finishQuery(message: string) {
        clearTimeout(queryTimeout);
        queryTimeout = undefined;
        queryButton.disabled = !ledTest || !characteristic;
        queryStatus.textContent = message;
    }

    queryButton.addEventListener("click", async () => {
        const target = ledTest;
        if (!target || !characteristic || queryTimeout !== undefined) return;
        queryButton.disabled = true;
        queryStatus.textContent = "Waiting for the keyboard’s reply…";
        try {
            await setSubscription();
            if (target !== ledTest) return;
            if (!listening) {
                finishQuery("Could not start Raw MIDI capture. Reconnect Bluetooth and try again.");
                return;
            }
            queryTimeout = setTimeout(() => finishQuery("The keyboard did not reply. Check Raw MIDI for the outgoing query."), 2500);
            await target(inControlStatusNote);
        } catch (error) {
            if (target === ledTest) finishQuery(error instanceof Error ? error.message : "Status query failed.");
        }
    });

    function isStatusPacket([header, status, number]: UsbMidiPacket) {
        return header === 0x19 && status === 0x9f && number === inControlStatusNote;
    }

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

    function packetActivity(output: boolean, packet: UsbMidiPacket) {
        const [header, status, number, value] = packet;
        const kind = status >> 4;
        if (!output && isStatusPacket(packet) && value < 16) {
            padsInControl = Boolean(value & 8);
            const labels = ["Mute/Solo", "Faders", "Knobs", "Pads"];
            finishQuery(labels.map((label, bit) => label + " " + (value & (1 << bit) ? "on" : "off")).join(" · "));
        }
        if (output && (header >> 4) === 1 && [0x9f, 0x91, 0x92, 0xbf, 0xb1, 0xb2].includes(status)) {
            const element = kind === 9 ? pads.get(number) : buttons.get(number);
            element?.toggleAttribute("data-lit", Boolean(value));
            const color = ledPalette.find(entry => entry[0] === value)?.[2] ?? dimColors[value];
            if (color) element?.style.setProperty("--led-color", color);
            else element?.style.removeProperty("--led-color");
        } else if (!output && kind === 11) {
            buttons.get(number)?.toggleAttribute("data-pressed", Boolean(value));
        } else if (!output && (status & 15) === 9 && (kind === 8 || kind === 9)) {
            pads.get(number)?.toggleAttribute("data-pressed", kind === 9 && Boolean(value));
        }
    }

    function receive() {
        const data = characteristic?.value;
        if (!data || data.byteLength % 10) return;
        for (let offset = 0; offset < data.byteLength; offset += 10) {
            const sequence = data.getUint8(offset);
            if (previousSequence !== undefined) skipped += (sequence - previousSequence - 1) & 255;
            previousSequence = sequence;
            const output = data.getUint8(offset + 1) === 1;
            const packet: UsbMidiPacket = [
                data.getUint8(offset + 6), data.getUint8(offset + 7),
                data.getUint8(offset + 8), data.getUint8(offset + 9),
            ];
            packetActivity(output, packet);
            if (paused || (view !== "raw-midi" && !isStatusPacket(packet) && !(output && (packet[0] >> 4) === 1))) continue;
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
        return subscription;
    }

    function updateView() {
        const requested = location.hash.slice(1);
        view = ["mixer", "songs", "display", "keyboard", "raw-midi"].includes(requested) ? requested : "mixer";
        for (const link of links) {
            const selected = link.hash === "#" + view;
            requiredElement(link.hash + "-view", HTMLElement).hidden = !selected;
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
    requiredElement("#trace-clear", HTMLButtonElement).addEventListener("click", () => {
        records.length = 0;
        received = skipped = 0;
        renderTrace();
    });
    updateView();

    return {
        async connect(service: BluetoothRemoteGATTService) {
            connection = service;
            try {
                const value = await service.getCharacteristic(traceId);
                if (connection !== service) return;
                characteristic = value;
                value.addEventListener("characteristicvaluechanged", receive);
            } catch {
                if (connection === service) traceStatus.textContent = "Raw capture requires the debugger firmware on your ESP32.";
            }
            if (connection === service) await setSubscription();
        },
        setLedTest(test: LedCommand | undefined, rgb: boolean) {
            ledTest = test;
            rgbSupported = rgb && Boolean(test);
            rgbFields.disabled = !rgbSupported;
            rgbStatus.textContent = rgbSupported ? "Choose a pad and apply a lighting effect."
                : "Update the ESP32 firmware to control the RGB pads.";
            setLedButtonsEnabled(Boolean(test));
            finishQuery(test && characteristic ? "Read the mode and Mute/Solo LEDs from the keyboard."
                : "InControl status requires the updated firmware and Raw MIDI capture.");
            ledStatus.textContent = test ? "Choose a button to test."
                : "The board did not report LED test support. Check the firmware and reconnect.";
        },
        setLightPatternControl(control: ((mode: number) => Promise<void>) | undefined, morePatterns: boolean, screenColors: boolean) {
            for (const option of patternMode.options) {
                const mode = Number(option.value);
                option.disabled = mode === 9 ? !screenColors : mode >= 4 && !morePatterns;
            }
            if (patternMode.selectedOptions[0]?.disabled) patternMode.value = "0";
            setPattern = control;
            patternFields.disabled = !control;
            patternStatus.textContent = control ? "Choose a pattern to try."
                : "Update the ESP32 firmware to select lighting patterns.";
        },
        disconnect() {
            setPattern = undefined;
            patternFields.disabled = true;
            patternStatus.textContent = "Connect Bluetooth to choose a lighting pattern.";
            connection = undefined;
            ledTest = undefined;
            rgbSupported = padsInControl = false;
            rgbFields.disabled = true;
            rgbStatus.textContent = "Connect Bluetooth to control the RGB pads.";
            finishQuery("Connect Bluetooth to read the keyboard’s InControl LEDs.");
            setLedButtonsEnabled(false);
            ledStatus.textContent = "Connect Bluetooth to test the LEDs.";
            characteristic?.removeEventListener("characteristicvaluechanged", receive);
            characteristic = undefined;
            listening = false;
            previousSequence = undefined;
            traceStatus.textContent = "Connect Bluetooth to start capturing.";
            for (const element of [...buttons.values(), ...pads.values()]) {
                element.removeAttribute("data-pressed");
                element.removeAttribute("data-lit");
                element.style.removeProperty("--led-color");
            }
        },
        notes(track: number, notes: ReadonlyMap<number, number>) {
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
        controls(data: DataView, extended: boolean) {
            const setLevel = (element: HTMLElement, value: number) => {
                if (value < 128) element.style.setProperty("--level", value / 127 * 100 + "%");
            };
            const setKnob = (element: HTMLElement, value: number) => {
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
