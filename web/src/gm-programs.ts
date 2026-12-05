// GeneralUser GS bank 0, in MIDI program order.
const families = [
    ["Pianos",
        "Grand Piano", "Bright Grand Piano", "Electric Grand Piano", "Honky-Tonk Piano",
        "Tine Electric Piano", "FM Electric Piano", "Harpsichord", "Clavinet"],
    ["Mallets and bells",
        "Celeste", "Glockenspiel", "Music Box", "Vibraphone",
        "Marimba", "Xylophone", "Tubular Bells", "Dulcimer"],
    ["Organs",
        "Tonewheel Organ", "Percussive Organ", "Rock Organ", "Pipe Organ",
        "Reed Organ", "Accordion", "Harmonica", "Bandoneon"],
    ["Guitars",
        "Nylon Guitar", "Steel Guitar", "Jazz Guitar", "Clean Guitar",
        "Muted Guitar", "Overdrive Guitar", "Distortion Guitar", "Guitar Harmonics"],
    ["Basses",
        "Acoustic Bass", "Finger Bass", "Pick Bass", "Fretless Bass",
        "Slap Bass 1", "Slap Bass 2", "Synth Bass 1", "Synth Bass 2"],
    ["Strings",
        "Violin", "Viola", "Cello", "Double Bass",
        "Tremolo Strings", "Pizzicato Strings", "Orchestral Harp", "Timpani"],
    ["Ensembles and voices",
        "Fast Strings", "Slow Strings", "Synth Strings 1", "Synth Strings 2",
        "Concert Choir", "Voice Oohs", "Synth Voice", "Orchestra Hit"],
    ["Brass",
        "Trumpet", "Trombone", "Tuba", "Muted Trumpet",
        "French Horns", "Brass Section", "Synth Brass 1", "Synth Brass 2"],
    ["Reeds",
        "Soprano Sax", "Alto Sax", "Tenor Sax", "Baritone Sax",
        "Oboe", "English Horn", "Bassoon", "Clarinet"],
    ["Pipes and flutes",
        "Piccolo", "Flute", "Recorder", "Pan Flute",
        "Bottle Blow", "Shakuhachi", "Whistle", "Ocarina"],
    ["Synth leads",
        "Square Lead", "Saw Lead", "Synth Calliope", "Chiffer Lead",
        "Charang", "Solo Vox", "5th Saw Wave", "Bass & Lead"],
    ["Synth pads",
        "Fantasia", "Warm Pad", "Polysynth", "Space Voice",
        "Bowed Glass", "Metal Pad", "Halo Pad", "Sweep Pad"],
    ["Synth effects",
        "Ice Rain", "Soundtrack", "Crystal", "Atmosphere",
        "Brightness", "Goblin", "Echo Drops", "Star Theme"],
    ["World instruments",
        "Sitar", "Banjo", "Shamisen", "Koto",
        "Kalimba", "Bagpipes", "Fiddle", "Shenai"],
    ["Percussive instruments",
        "Tinker Bell", "Agogo", "Steel Drums", "Wood Block",
        "Taiko Drum", "Melodic Tom", "Synth Drum", "Reverse Cymbal"],
    ["Sound effects",
        "Fret Noise", "Breath Noise", "Seashore", "Birds",
        "Telephone 1", "Helicopter", "Applause", "Gun Shot"],
];

export function appendGeneralMidiPrograms(select: HTMLSelectElement, prefix = "") {
    families.forEach(([family, ...names], index) => {
        const group = document.createElement("optgroup");
        group.label = family;
        names.forEach((name, offset) => group.append(new Option(name, prefix + (index * 8 + offset))));
        select.append(group);
    });
}
