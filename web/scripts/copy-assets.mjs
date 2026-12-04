import { cp, mkdir } from "node:fs/promises";

const root = new URL("../", import.meta.url);
const output = new URL("dist/", root);
await mkdir(output, { recursive: true });
for (const asset of ["index.html", "debugger.css", "manifest.webmanifest", "icons", "samples"]) {
    await cp(new URL(asset, root), new URL(asset, output), { recursive: true });
}
