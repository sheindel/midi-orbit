import { pianoSamples } from "./piano-samples.js";

declare const self: ServiceWorkerGlobalScope;
export {};

const worker = self;

const cachePrefix = "midi-orbit-audio-" + worker.registration.scope + "-";
const cacheName = cachePrefix + "v11";
const assets = [
    "./",
    "./orbit-audio.js",
    "./piano-samples.js",
    "./dom.js",
    "./debugger.js",
    "./debugger.css",
    "./songs.js",
    "./stream.js",
    "./midi-file.js",
    "./browser-playback.js",
    "./gm-audio.js",
    "./gm-programs.js",
    "./spessasynth_processor.min.js",
    "./orbit_demo.mid",
    "./samples/general-midi/LICENSE.txt",
    "./manifest.webmanifest",
    "./icons/orbit-180.png",
    "./icons/orbit-192.png",
    "./icons/orbit-512.png",
    "./samples/piano/credits.txt",
    ...pianoSamples.map(sample => sample.path),
].map(path => new URL(path, worker.registration.scope).href);
const startUrl = assets[0];

worker.addEventListener("install", event => {
    event.waitUntil(caches.open(cacheName).then(cache => cache.addAll(
        assets.map(url => new Request(url, { cache: "reload" })),
    )));
});

worker.addEventListener("activate", event => {
    event.waitUntil(caches.keys().then(keys => Promise.all(
        keys.filter(key => key.startsWith(cachePrefix) && key !== cacheName)
            .map(key => caches.delete(key)),
    )).then(() => worker.clients.claim()));
});

worker.addEventListener("fetch", event => {
    const { request } = event;
    const url = new URL(request.url);
    const entryPoint = request.mode === "navigate" &&
        (url.origin + url.pathname === startUrl || url.origin + url.pathname === startUrl + "index.html");
    if (request.method !== "GET" || (!entryPoint && !assets.includes(url.href))) return;

    event.respondWith((async () => {
        const cache = await caches.open(cacheName);
        const key = entryPoint ? startUrl : request;
        try {
            const response = await fetch(request);
            if (response.ok) {
                try {
                    await cache.put(key, response.clone());
                } catch (error) {
                    console.warn("MIDI Orbit could not refresh its offline cache", error);
                }
                return response;
            }
            return (await cache.match(key)) || response;
        } catch (error) {
            const cached = await cache.match(key);
            if (cached) return cached;
            throw error;
        }
    })());
});
