import { cp, mkdir } from "node:fs/promises";

const root = new URL("../", import.meta.url);
const output = new URL("dist/", root);
await mkdir(output, { recursive: true });
for (const asset of ["index.html", "debugger.css", "manifest.webmanifest", "icons", "samples"]) {
    await cp(new URL(asset, root), new URL(asset, output), { recursive: true });
}
await cp(new URL("../firmware/songs/orbit_demo.mid", root), new URL("orbit_demo.mid", output));
await cp(new URL("node_modules/spessasynth_lib/dist/spessasynth_processor.min.js", root),
    new URL("spessasynth_processor.min.js", output));
for (const library of ["spessasynth_lib", "spessasynth_core", "fflate", "stb-vorbis"]) {
    await cp(new URL(`node_modules/${library}/LICENSE`, root), new URL(`${library}-LICENSE.txt`, output));
}
