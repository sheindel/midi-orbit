export const pianoSamples = ([
    [21, "A0"], [27, "Ds1"], [33, "A1"], [39, "Ds2"],
    [45, "A2"], [51, "Ds3"], [57, "A3"], [63, "Ds4"],
    [69, "A4"], [75, "Ds5"], [81, "A5"], [87, "Ds6"],
    [93, "A6"], [99, "Ds7"], [105, "A7"], [108, "C8"],
] as const).map(([note, name]) => ({ note, path: `./samples/piano/${name}.mp3` }));
