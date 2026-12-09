"use strict";

const root = document.documentElement;
const rail = document.querySelector("#rail");
const pane = document.querySelector("#pane");
const sampleFrame = document.querySelector("#sample-frame");
const sampleHandle = document.querySelector("#sample-divider");
const focusable = "button:not([disabled]),input:not([disabled])";
const tvRemote = !!window.ChiakiAndroid;
// Sections are the catalog's groups; Input is shown as Controls.
const sections = ["Play", "Picture", "Motion", "Stream", "Sound", "Input", "Consoles", "General"];
const liveSections = ["Picture", "Motion", "Sound"];
const descriptions = {
    Picture: "Choose how the video is decoded and drawn on this display.",
    Stream: "Resolution, frame rate, bitrate and codec take effect on the next connection.",
    Sound: "Choose your playback and microphone devices.",
    Input: "Set up your keyboard, mouse and controller.",
    Consoles: "Manage connections to your PlayStation.",
    General: "Manage profiles, privacy and session behavior.",
    "Advanced picture": "Fine-tune libplacebo processing for the Custom render preset.",
};
const presetNotes = [
    "Prioritizes rendering speed.",
    "Balances rendering quality and GPU load.",
    "High-quality filtering without a spatial shader.",
    "Sharpens an enlarged image using FSR or FSRCNNX.",
    "Uses the ArtCNN model, which also reduces compression artifacts, when the image is enlarged enough.",
    "Uses your advanced picture settings.",
];
const motionNotes = [
    "Tracks moving objects. Unreliable turns can drop to source FPS.",
    "Moves the whole image during a pan. Independent motion can stay at source FPS.",
    "Crossfades between frames. Fast motion can show a double edge.",
    "Shows each game frame as it arrives and predicts the next. Adds almost no lag; edges smear when motion changes.",
];
const scalerDescriptions = {
    "GPU sampling": "Uses the graphics hardware’s built-in sampling. Fast and simple.",
    Nearest: "Keeps each pixel square. Gives pixel art crisp blocks and 3D scenes jagged diagonals.",
    Bilinear: "Blends adjacent pixels. Fast, with a softer image.",
    Oversample: "Preserves distinct pixels and softens their boundaries at fractional scales.",
    Bicubic: "Balances smooth edges and visible detail with moderate GPU work.",
    Gaussian: "Softens transitions. Useful when fine patterns look noisy.",
    "Catmull Rom": "Keeps edges crisp. Look for light or dark outlines around high-contrast text.",
    Lanczos: "Retains fine texture. Thin lines can develop halos.",
    "EWA Lanczos": "Smooths diagonals and curves. The gentlest of the three EWA choices.",
    "EWA Lanczos Sharp": "A good starting point for 1080p to 1440p. Keeps small text and diagonal edges clear.",
    "EWA Lanczos Sharpest": "Emphasizes fine detail most. Watch for halos around wires and shimmer as the camera moves.",
    FSR: "Uses nearby edges to reconstruct and sharpen detail as the image grows.",
    "FSRCNNX x2 8-0-4-1": "Uses a lighter neural filter above 1.3× enlargement and FSR for smaller increases.",
    "FSRCNNX x2 16-0-4-1": "Uses a heavier neural filter above 1.3× enlargement. Compare detail and FPS against the lighter version.",
    Box: "Averages source pixels. Fast, but small diagonal features can look uneven.",
    Hermite: "Gently smooths the reduced image with little ringing.",
    Mitchell: "Balances sharpness and smoothing when shrinking the image.",
    "Match upscaler": "Follows the main enlargement filter for lower-resolution color.",
    "Match downscaler": "Follows the main reduction filter for individual image planes.",
};
const presets = catalog.videoPreset.options;
const modes = ["Fit", "Stretch", "Zoom"];
const bitrates = [0, 15000, 30000, 50000];
const advancedGroups = ["Scaling", "Image processing", "Display and HDR", "Gamut mapping", "Tone mapping"];
const lead = [
    "videoPreset", "pictureDetail", "resolution", "fps", "bitrate", "codec", "audioVolume", "audioOutDevice",
    "audioInDevice", "keyboardEnabled", "mouseTouchEnabled", "streamMenuEnabled", "placeboUpscaler", "placeboDownscaler",
];

let state,
    section = "Play",
    liveSection = "Picture",
    // Pages opened inside the pane, each remembering the control that opened it.
    pages = [],
    selected = "",
    lastScreen = "",
    pendingFocus = "",
    nativeReturnFocus = "",
    noticeTimer,
    postMessage;
let streamConsole = "",
    streamRoute = "Local";
let movingLens = false,
    lastPictureControl = "",
    hiddenPanel = null,
    pictureInput = "pointer";
let sampleSplit = -1,
    sampleTrial = 0,
    sampleOriginal = false;
let draft = {},
    draftId = "",
    formOpener = "";

function send(action, data = {}) {
    postMessage({ action, ...data });
}
function el(tag, cls, text) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined) node.textContent = text;
    return node;
}
function button(label, key, cls, click) {
    const b = el("button", cls, label);
    b.type = "button";
    b.dataset.key = key;
    b.onclick = click;
    return b;
}
function focusKey(key) {
    const item = [...document.querySelectorAll(focusable)].find(
        (x) => x.dataset.key === key && x.getClientRects().length,
    );
    if (item) focusOn(item);
    return !!item;
}
// The page can lack system focus (gamescope, an inactive window), where :focus never matches
// and no focus event fires, so the selected control carries a class.
function mark(item) {
    document.querySelector(".focused")?.classList.remove("focused");
    item.classList.add("focused");
    const help = document.querySelector("#help");
    if (help) {
        help.textContent = item.dataset.help || "";
        help.hidden = !help.textContent;
    }
    pane.classList.toggle("adjusting", !!item.adjust);
}
function focusOn(item) {
    item.focus({ preventScroll: true });
    mark(item);
}
function notice(message) {
    const box = document.querySelector("#notice");
    box.textContent = message;
    clearTimeout(noticeTimer);
    noticeTimer = setTimeout(() => (box.textContent = ""), 3200);
}
window.tvNotice = (title, text) => notice([title, text].filter(Boolean).join(" · "));

const live = () => state.screen === "picture";
const page = () => pages[pages.length - 1];
// Try live picture stays behind the pages opened from it.
const sampling = () => state?.screen === "home" && pages.some((p) => p.kind === "sample");
const currentSection = () => (live() ? liveSection : section);
const sectionTitle = (name) => (name === "Input" ? "Controls" : name);

// Android lists the native pages it offers, describes the settings groups it fills differently,
// sets oneStreamProfile, because one stream setting there covers every console and connection,
// and says whether its screen is HDR; the desktop does none of these.
function hostOffers(nativePage) {
    return !state.nativePages || state.nativePages.includes(nativePage);
}
function hasGroup(name) {
    return Object.entries(catalog).some(([key, rule]) => rule.group === name && key in state.values);
}
function available() {
    if (live()) return liveSections.filter((name) => name !== "Motion" || state.motion);
    return sections.filter((name) =>
        name === "Play" || name === "Consoles" ? true
            : name === "Motion" ? state.motion || "vSyncEnabled" in state.values
            : hasGroup(name));
}
function currentHost() {
    return state.hosts.find((h) => h.id === selected) || state.hosts[0];
}
function hostStatus(host) {
    return host.state === "standby" ? "Rest mode" : host.state === "ready" ? "Ready to play" : host.route;
}
function streamProfile() {
    const host = currentHost();
    if (!streamConsole) streamConsole = host?.ps5 === false ? "PS4" : "PS5";
    return streamRoute + streamConsole;
}

function selectSection(name, focus) {
    if (live()) liveSection = name;
    else section = name;
    pages = [];
    pendingFocus = focus || "rail-" + name;
    render();
}
function open(next) {
    pages.push({ ...next, opener: document.activeElement?.dataset.key || "" });
    pendingFocus = "";
    render();
}
function native(next) {
    nativeReturnFocus = document.activeElement?.dataset.key || "";
    send("native", { page: next });
}
function setValue(key, value) {
    send(live() ? "customSetting" : "setting", { key, value });
}
function hideControls() {
    movingLens = false;
    send("hide", { input: pictureInput });
}

function options(key) {
    const rule = catalog[key];
    if (key === "decoder")
        return (state.devices[key] || []).map((v) => ({
            label: v === "none" ? "Software" : v === "auto" ? "Automatic" : v === "videotoolbox" ? "VideoToolbox" : v,
            value: v === "none" ? "" : v,
        }));
    if (rule.devices)
        return [
            { label: "Automatic", value: "" },
            ...(state.devices[key] || [])
                .filter((v) => v && v.toLowerCase() !== "auto" && v.toLowerCase() !== "default")
                .map((v) => ({ label: v, value: v })),
        ];
    return (rule.options || []).filter(
        (o) => !(key.startsWith("codec") && o.value === 2 && (state.values.rendererBackend === 1 || state.hdr === false)),
    );
}
function stepDigits(key) {
    return (String(catalog[key].step).split(".")[1] || "").length;
}
function numericValue(key) {
    return String(Number(state.values[key].toFixed(stepDigits(key))));
}
function valueLabel(key) {
    if (typeof state.values[key] === "number" && catalog[key].step) return numericValue(key);
    return options(key).find((o) => o.value === state.values[key])?.label ?? String(state.values[key]);
}
const mbps = (value) => (value ? value / 1000 + " Mbps" : "Auto");
function motionSummary() {
    const { target, methods, method } = state.motion;
    return target ? target + " fps, " + methods[method] : "Off";
}
function rateNote() {
    const motion = state.motion,
        delay = motion.delayMs || 40;
    if (motion.status) return motion.status;
    if (motion.target && !motion.rate) return "Using source frames.";
    if (motion.target > motion.rate) return `Limited to ${motion.rate} fps. About ${delay} ms delay.`;
    return `For 30 fps games. Adds about ${delay} ms of delay.` + (motion.display ? ` ${motion.display} Hz display.` : "");
}

// Everything shown as "one of a list": a title, the list, the current value and how to set it.
function choice(id) {
    const list = (labels, help = []) => labels.map((label, value) => ({ label, value, help: help[value] }));
    if (id === "frameGeneration")
        return { title: "Frame generation", help: rateNote(), current: state.motion.target,
            list: [0, 60, 90, 120, 240].map((value) => ({ value, label: value ? value + " fps" : "Off" })),
            set: (value) => send("frameGeneration", { value }) };
    if (id === "frameMethod")
        return { title: "Method", current: state.motion.method, list: list(state.motion.methods, motionNotes),
            set: (value) => send("frameMethod", { value }) };
    if (id === "rtxVideo")
        return { title: "RTX Video Super Resolution", help: "Sharpens enlarged SDR video on supported NVIDIA GPUs.",
            current: state.rtxVideo.quality, list: list(["Off", "Low", "Medium", "High", "Ultra"]),
            set: (value) => send("rtxVideo", { value }) };
    if (id === "trial")
        return { title: "Picture preset", current: state.trial,
            list: presets.map((o) => ({ ...o, help: presetNotes[o.value] })), set: (value) => send("trial", { value }) };
    if (id === "mode")
        return { title: "Framing", help: "Framing applies to this session.", current: state.trialMode, list: list(modes),
            set: (value) => send("mode", { value }) };
    if (id === "streamConsole" || id === "streamRoute") {
        const consoles = id === "streamConsole";
        return { title: consoles ? "Console" : "Connection", current: consoles ? streamConsole : streamRoute,
            list: (consoles ? ["PS5", "PS4"] : ["Local", "Remote"]).map((value) => ({ value, label: value })),
            set: (value) => {
                if (consoles) streamConsole = value;
                else streamRoute = value;
                render();
            } };
    }
    const rule = catalog[id];
    const set = (value) => setValue(id, value);
    if (id.startsWith("bitrate"))
        return { title: "Bitrate", help: rule.help, current: state.values[id], set, label: mbps(state.values[id]),
            list: bitrates.map((value) => ({ value, label: mbps(value) })) };
    return { title: rule.label, help: rule.help, current: state.values[id], set,
        list: options(id).map((o) => ({ ...o,
            help: o.help || (id === "videoPreset" ? presetNotes[o.value] : /scaler$/.test(id) ? scalerDescriptions[o.label] : ""),
        })) };
}

// Rows never change on Left or Right, so a stick or D-pad passing over them is harmless:
// selecting a row opens its choices or its adjuster, and a switch flips when selected.
function row(key, label, value, { help, select } = {}) {
    const b = button("", key, "row", select);
    b.append(el("span", "row-label", label));
    if (value !== undefined) b.append(el("span", "val", value));
    if (help) b.dataset.help = help;
    return b;
}
function linkRow(key, label, value, select, help) {
    const b = row(key, label, value, { select, help });
    b.classList.add("link");
    return b;
}
function choiceRow(id) {
    const c = choice(id);
    const item = c.list.find((o) => o.value === c.current);
    return linkRow("set-" + id, c.title, item?.label ?? c.label ?? String(c.current),
        () => open({ kind: "options", id }), item?.help || c.help);
}
function switchRow(key, label, on, flip, help) {
    const b = row(key, label, on ? "On" : "Off", { help, select: flip });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", String(on));
    return b;
}
// A value changed in fixed steps: the trial values during play and Try live picture's detail.
function stepper(id) {
    const percent = (value) => value + "%";
    if (id === "detail")
        return { title: "Fine detail", value: state.trialDetail, text: percent(state.trialDetail), min: 0, max: 100, step: 25,
            set: (value) => send("detail", { value }) };
    if (id === "sampleDetail")
        return { title: "Fine detail", value: sampleTrial, text: percent(sampleTrial), min: 0, max: 100, step: 25,
            set: (value) => {
                sampleTrial = value;
                sampleOriginal = false;
                render();
            } };
    if (id === "zoom")
        return { title: "Zoom", value: state.trialZoom, text: state.trialZoom.toFixed(2), min: -1, max: 4, step: 0.05,
            set: (value) => send("zoom", { value }) };
    const volume = state.values.audioVolume;
    return { title: "Volume", value: volume, text: percent(Math.round((volume * 100) / 128)), min: 0, max: 128, step: 8,
        set: (value) => send("playSetting", { key: "audioVolume", value }) };
}
function stepRow(id) {
    const s = stepper(id);
    return linkRow("set-" + id, s.title, s.text, () => open({ kind: "step", id }));
}
// A host replaces a row's help through state.help where the setting works differently there.
function settingRow(key) {
    const rule = catalog[key],
        value = state.values[key],
        help = state.help?.[key] || rule.help;
    if (rule.toggle) return switchRow("set-" + key, rule.label, value, () => setValue(key, !value), help);
    if (!rule.step || key.startsWith("bitrate")) return choiceRow(key);
    return linkRow("set-" + key, rule.label, numericValue(key) + (key === "pictureDetail" ? "%" : ""),
        () => open({ kind: "number", id: key }), help);
}

function shown(key, rule) {
    if (!(key in state.values)) return false;
    if (key.startsWith("customResolution") && state.values.windowType !== 1) return false;
    if (/(Local|Remote)PS[45]$/.test(key) && !key.endsWith(streamProfile())) return false;
    return !rule.requires || Object.entries(rule.requires).every(([k, v]) => state.values[k] === v);
}
function groupKeys(group) {
    const rank = (k) => {
        const i = lead.findIndex((x) => k === x || (/^(resolution|fps|bitrate|codec)$/.test(x) && k.startsWith(x)));
        return i < 0 ? 100 : i;
    };
    return Object.entries(catalog)
        .filter(([key, rule]) => rule.group === group && shown(key, rule))
        .map(([key]) => key)
        .sort((a, b) => rank(a) - rank(b));
}
function advancedCategory(key) {
    if (key.includes("ToneMapping")) return "Tone mapping";
    if (key.includes("GamutMapping")) return "Gamut mapping";
    if (key.startsWith("display") || key.includes("PeakDetection") || key.includes("ColorMapping"))
        return "Display and HDR";
    if (/scaler|Antiringing|FrameMixer/.test(key)) return "Scaling";
    return "Image processing";
}

function head(title, text) {
    const top = el("header", "pane-head");
    if (page()) {
        const back = button("‹  Back", "back", "back", goBack);
        back.setAttribute("aria-label", "Back");
        top.append(back);
    }
    top.append(el("h1", "", title));
    if (text) top.append(el("p", "desc", text));
    pane.append(top);
}
function body(...rows) {
    const list = el("div", "pane-body");
    list.append(...rows.filter(Boolean));
    pane.append(list);
    return list;
}

function playPane() {
    const host = currentHost();
    const top = el("header", "pane-head");
    if (host) {
        const status = el("p", "status");
        status.append(el("i", "lamp " + host.state), document.createTextNode(hostStatus(host)));
        top.append(status);
    }
    top.append(
        el("h1", "", host?.name || (host ? "Your console" : "Add your console")),
        el("p", "desc", host
            ? host.ps5 == null ? "Remote Play" : host.ps5 ? "PlayStation 5" : "PlayStation 4"
            : state.discovery
              ? "Searching your local network. You can also add an address."
              : "Add an address or turn on console discovery."));
    pane.append(top);
    const go = button(
        !host ? "Add console" : !host.registered ? "Register console" : host.state === "standby" ? "Wake and connect" : "Connect",
        "connect", "go", () => (host ? send("connect", { id: host.id }) : native("add")));
    const rows = [go];
    if (new Set(state.hosts.map((h) => h.console)).size > 1)
        rows.push(linkRow("switch", "Switch console", host.route, () => open({ kind: "routes" })));
    const values = state.values;
    streamConsole = host?.ps5 === false ? "PS4" : "PS5";
    streamRoute = host?.route === "PlayStation Network" ? "Remote" : "Local";
    const profile = streamProfile();
    const next = [];
    for (const [name, label] of [["resolution", "Resolution"], ["fps", "Frame rate"]])
        if (name + profile in values)
            next.push(linkRow("next-" + name, label, valueLabel(name + profile),
                () => selectSection("Stream", "set-" + name + profile)));
    if (state.motion)
        next.push(linkRow("next-motion", "Frame generation", motionSummary(),
            () => selectSection("Motion", "set-frameGeneration")));
    if ("videoPreset" in values)
        next.push(linkRow("next-preset", catalog.videoPreset.label, valueLabel("videoPreset"),
            () => selectSection("Picture", "set-videoPreset")));
    if (next.length) rows.push(el("h2", "", "For the next stream"), ...next);
    body(...rows);
}

function sectionPane(name) {
    head(sectionTitle(name), name === "Motion" ? "" : state.descriptions?.[name] || descriptions[name]);
    const host = currentHost();
    const rows = [];
    if (name === "Picture") {
        const rest = groupKeys("Picture").filter((key) => !["videoPreset", "pictureDetail", "vSyncEnabled"].includes(key));
        if ("videoPreset" in state.values) rows.push(settingRow("videoPreset"));
        if ("pictureDetail" in state.values) rows.push(settingRow("pictureDetail"));
        if (state.rtxVideo) rows.push(choiceRow("rtxVideo"));
        if ("pictureDetail" in state.values)
            rows.push(linkRow("sample", "Try live picture", undefined, startSample,
                "Try fine detail on sample footage and compare it with your original picture."));
        rows.push(...rest.map(settingRow));
        if (hasGroup("Advanced picture"))
            rows.push(linkRow("advanced", "Advanced picture", undefined, () => open({ kind: "advanced" }),
                descriptions["Advanced picture"]));
    } else if (name === "Motion") {
        if (state.motion) rows.push(choiceRow("frameGeneration"), choiceRow("frameMethod"));
        if ("vSyncEnabled" in state.values) rows.push(settingRow("vSyncEnabled"));
    } else if (name === "Consoles") {
        rows.push(switchRow("discovery", "Find consoles on this network", state.discovery, () => send("discovery")));
        if (hostOffers("add")) rows.push(linkRow("add", "Add console", undefined, () => native("add")));
        if (state.hosts.length > 1)
            rows.push(linkRow("routes", "Connection routes", undefined, () => open({ kind: "routes" })));
        if (host?.registered && hostOffers("pin"))
            rows.push(linkRow("pin", "Console login PIN", undefined, () => send("pin", { id: host.id })));
        if (host?.registered && host.route !== "PlayStation Network")
            rows.push(linkRow("wake", "Wake console", undefined, () => send("wake", { id: host.id })));
        if (host?.removable)
            rows.push(linkRow("remove", host.route === "Manual connection" ? "Remove manual address" : "Hide console",
                undefined, () => send("remove", { id: host.id })));
        if (hostOffers("consoles"))
            rows.push(linkRow("manage", "Manage paired and hidden consoles", undefined, () => native("consoles")));
    } else {
        if (name === "Stream" && !state.oneStreamProfile) rows.push(choiceRow("streamConsole"), choiceRow("streamRoute"));
        rows.push(...groupKeys(name).map(settingRow));
        if (name === "Input") {
            if (hostOffers("keys")) rows.push(linkRow("keys", "Keyboard bindings", undefined, () => native("keys")));
            if (hostOffers("controllers"))
                rows.push(linkRow("controllers", "Controller bindings", undefined, () => native("controllers")));
        }
        if (name === "General") {
            if (hostOffers("profiles")) rows.push(linkRow("profiles", "Profiles", undefined, () => native("profiles")));
            if (hostOffers("config"))
                rows.push(linkRow("config", "Account, import and export", undefined, () => native("config")));
            if (state.version) rows.push(el("p", "note", state.version));
        }
    }
    body(...rows);
}

function statsRow() {
    const on = state.values.showStreamStats;
    return switchRow("stats", "FPS and stream statistics", on, () => send("playSetting", { key: "showStreamStats", value: !on }));
}
// Presses Right and Left in a console menu and times the picture's answer.
function lagRow() {
    const lag = state.lag || {};
    const value = lag.running ? `Measuring ${lag.done} / ${lag.presses}` : lag.ms ? `${lag.ms} ms` : undefined;
    const help = lag.error ? lag.error
        : lag.ms && !lag.running ? `Console and network ${lag.network} ms · decoding ${lag.decode} ms · frame generation ${lag.hold} ms · ${lag.low}–${lag.high} ms over ${lag.presses} presses`
        : "Open a PS5 menu with a still background first. Presses Right and Left ten times.";
    const measure = linkRow("lag", "Measure input lag", value, () => send("measureLag"), help);
    measure.disabled = !state.connected;
    return measure;
}
function liveDirty() {
    return state.customEdited || state.motionEdited || state.savedZoom !== state.trialZoom ||
        state.savedDetail !== state.trialDetail || state.saved !== state.trial || state.savedMode !== state.trialMode;
}
function livePane(name) {
    head(name);
    const rows = [];
    if (name === "Picture") {
        rows.push(choiceRow("trial"), stepRow("detail"), choiceRow("mode"));
        if (state.trialMode === 2) rows.push(stepRow("zoom"));
        if (hasGroup("Advanced picture"))
            rows.push(linkRow("advanced", "Advanced picture", undefined, () => open({ kind: "advanced" })));
        if (!state.motion) rows.push(statsRow());
        rows.push(el("p", "note", state.controller
            ? "Move and look with the sticks · L1 / R1 change preset" : "[ / ] cycle presets"));
        if (state.source?.width && state.output?.width)
            rows.push(el("p", "note", `Stream ${state.source.width} × ${state.source.height} → Output ${state.output.width} × ${state.output.height}`));
    } else if (name === "Motion") {
        const method = choiceRow("frameMethod");
        method.querySelector(".row-label").append(el("small", "tag", state.controller ? "L1 / R1" : "[ / ]"));
        rows.push(choiceRow("frameGeneration"), method, statsRow(), lagRow());
    } else {
        rows.push(stepRow("volume"));
        const mic = linkRow("mic", state.muted ? "Unmute mic" : "Mute mic", undefined, () => send("mic"));
        mic.disabled = !state.connected;
        rows.push(mic);
    }
    body(...rows);
}

function optionsPage(id) {
    const c = choice(id);
    head(c.title, c.help);
    const rows = c.list.map((o) => {
        const b = row("option-" + o.value, o.label, undefined, {
            help: o.help,
            select: () => {
                c.set(o.value);
                // During play the list stays open, so choices can be tried one after another.
                if (!live()) goBack();
            },
        });
        b.setAttribute("aria-pressed", String(o.value === c.current));
        return b;
    });
    if (id.startsWith("bitrate")) {
        const custom = !bitrates.includes(c.current);
        const edit = linkRow("custom", "Custom…", custom ? mbps(c.current) : undefined, () => {
            pages[pages.length - 1] = { ...page(), kind: "number" };
            render();
        });
        edit.setAttribute("aria-pressed", String(custom));
        rows.push(edit);
    }
    body(...rows);
}
function numberPage(key) {
    const rule = catalog[key],
        bitrate = key.startsWith("bitrate"),
        scale = bitrate ? 1000 : 1;
    head(bitrate ? "Bitrate" : rule.label, rule.help);
    const field = el("input");
    field.type = "number";
    field.min = rule.min / scale;
    field.max = rule.max / scale;
    field.step = rule.step / scale;
    field.value = Number(numericValue(key)) / scale;
    field.dataset.key = "number";
    field.dataset.setting = key;
    field.setAttribute("aria-label", bitrate ? "Custom bitrate in Mbps" : rule.label);
    // Left and right cross the range in about twenty steps; typing sets an exact value.
    const coarse = bitrate ? scale : key === "pictureDetail" ? 25
        : Math.max(1, Math.round((rule.max - rule.min) / 20 / rule.step));
    const move = (dir) => {
        dir > 0 ? field.stepUp(coarse) : field.stepDown(coarse);
        if (field.reportValidity() && live()) setValue(key, Number(field.value));
    };
    const save = () => {
        if (!field.reportValidity() || field.value === "") return;
        setValue(key, bitrate ? Math.round(Number(field.value) * scale) : Number(field.value));
        goBack();
    };
    field.onkeydown = (e) => {
        if (e.key === "Enter") {
            e.preventDefault();
            save();
        }
    };
    const less = button("−", "decrease", "soft", () => move(-1)),
        more = button("+", "increase", "soft", () => move(1));
    less.adjust = more.adjust = field.adjust = move;
    field.commit = save;
    const controls = el("div", "number");
    controls.append(less, field, more);
    if (bitrate) controls.append(el("span", "desc", "Mbps"));
    body(controls, button(live() ? "Apply" : "Save", "save", "go small", save));
}
function stepPage(id) {
    const s = stepper(id);
    head(s.title);
    const move = (sign) => {
        const next = Math.max(s.min, Math.min(s.max, s.value + sign * s.step));
        if (next !== s.value) s.set(next);
    };
    const less = button("−", "decrease", "soft", () => move(-1)),
        more = button("+", "increase", "soft", () => move(1));
    less.adjust = more.adjust = move;
    const controls = el("div", "number");
    controls.append(less, el("output", "val", s.text), more);
    body(controls);
}
function advancedPage() {
    head("Advanced picture", descriptions["Advanced picture"]);
    body(...advancedGroups.map((name) => linkRow("category-" + name, name, undefined, () => open({ kind: "category", group: name }))));
}
function categoryPage(group) {
    head(group);
    const keys = Object.entries(catalog)
        .filter(([key, rule]) => rule.group === "Advanced picture" && shown(key, rule) && advancedCategory(key) === group)
        .map(([key]) => key);
    if (group === "Scaling") keys.sort((a, b) => Number(b === "placeboUpscaler") - Number(a === "placeboUpscaler"));
    body(...keys.map(settingRow));
}
function routesPage() {
    head("Console connections");
    body(...state.hosts.map((h) => {
        const b = row("route-" + h.id, h.name, h.route, {
            select: () => {
                selected = h.id;
                section = "Play";
                pages = [];
                pendingFocus = "connect";
                render();
            },
        });
        b.setAttribute("aria-pressed", String(h.id === currentHost()?.id));
        return b;
    }));
}

function useSampleSource(src) {
    for (const image of sampleFrame.querySelectorAll("img")) {
        if (src) image.src = src;
        else image.removeAttribute("src");
    }
}
window.tvSample = function (src) {
    if (sampling()) useSampleSource(src);
};
function startSample() {
    sampleTrial = state.values.pictureDetail;
    sampleOriginal = false;
    sampleSplit = -1;
    useSampleSource(document.querySelector("#poster").content.firstElementChild.src);
    open({ kind: "sample" });
    if (!window.matchMedia("(prefers-reduced-motion: reduce)").matches) send("sample");
}
function setDividerPosition(range, value) {
    range.value = value;
    range.style.setProperty("--original", value + "%");
    range.setAttribute("aria-valuetext", value + "% original, " + (100 - value) + "% filtered");
}
function updateDivider(value, sample) {
    const range = document.querySelector('[data-key="divider"]');
    if (range && value >= 0) setDividerPosition(range, value);
    if (sample) {
        sampleFrame.style.setProperty("--split", Math.max(0, value) + "%");
        sampleFrame.querySelector(".sample-original").hidden = value < 0;
        sampleHandle.hidden = value < 0;
    }
}
function setSampleSplit(value) {
    const changed = sampleSplit < 0 !== value < 0;
    sampleSplit = value;
    if (changed) {
        sampleOriginal = false;
        render();
    }
    updateDivider(value, true);
}
window.tvDivider = function (value) {
    if (state?.screen !== "picture") return;
    const changed = state.split < 0 !== value < 0;
    state.split = value;
    if (changed) render();
    updateDivider(value, false);
};
function dragSample(event) {
    const bounds = sampleFrame.getBoundingClientRect();
    setSampleSplit(Math.max(0, Math.min(100, Math.round((100 * (event.clientX - bounds.left)) / bounds.width))));
}
sampleHandle.onpointerdown = (event) => {
    sampleHandle.setPointerCapture(event.pointerId);
    dragSample(event);
};
sampleHandle.onpointermove = (event) => {
    if (sampleHandle.hasPointerCapture(event.pointerId)) dragSample(event);
};

// Compare, its divider and, during play, the magnifier.
function comparisonControls(foot, sample) {
    const value = sample ? sampleSplit : state.split;
    const enabled = value >= 0;
    const change = (percent) => (sample ? setSampleSplit(percent) : send("split", { value: percent }));
    const actions = el("div", "actions");
    const toggle = button("Compare", "split", "soft", () => {
        pendingFocus = enabled ? "split" : "divider";
        // The panel covers the left half of the picture, so the divider starts in the middle of
        // the half that shows.
        change(enabled ? -1 : 75);
    });
    toggle.setAttribute("aria-label", "Compare filters");
    toggle.title = enabled ? "Turn off filter comparison" : "Compare original and filtered picture";
    toggle.setAttribute("aria-pressed", String(enabled));
    actions.append(toggle);
    foot.append(actions);
    if (!enabled) return actions;
    const slider = el("label", "comparison-range");
    const range = el("input");
    range.type = "range";
    range.min = 0;
    range.max = 100;
    range.step = 1;
    range.dataset.key = "divider";
    range.setAttribute("aria-label", "Original and filtered divider");
    setDividerPosition(range, value);
    range.oninput = () => {
        const percent = Number(range.value);
        updateDivider(percent, sample);
        change(percent);
    };
    slider.append(el("span", "", "Original"), range, el("span", "", "Filtered"));
    foot.prepend(slider);
    if (sample) return actions;
    const lens = button("Magnify 3×", "lens", "soft", () => {
        pendingFocus = "lens";
        send("lens", { value: state.lens ? 0 : 1 });
    });
    lens.setAttribute("aria-pressed", String(!!state.lens));
    actions.append(lens);
    if (state.lens) {
        const move = button(movingLens ? "Done moving" : "Move spot", "lens-move", "soft", () => {
            movingLens = !movingLens;
            pendingFocus = "lens-move";
            render();
        });
        move.setAttribute("aria-pressed", String(movingLens));
        move.setAttribute("aria-description", "Use the directional buttons to move the spot. Press Enter or Select to finish.");
        move.title = "Click the picture to pick a spot, or select Move spot and use the arrows.";
        const freeze = button(state.lens === 2 ? "Unfreeze detail" : "Freeze detail", "lens-freeze", "soft", () =>
            send("lens", { value: state.lens === 2 ? 1 : 2 }));
        freeze.setAttribute("aria-pressed", String(state.lens === 2));
        actions.append(move, freeze);
    } else movingLens = false;
    return actions;
}
function trialActions(actions, dirty, original, compareFn, undoFn, keepFn) {
    if (!dirty) return;
    const compare = button(original ? "Show preview" : "Show saved", "compare", "soft", compareFn);
    compare.setAttribute("aria-pressed", String(original));
    actions.append(compare, button("Undo", "undo", "soft", undoFn), button("Keep", "keep", "go small", keepFn));
}
function sharpenSample() {
    const strength = (sampleOriginal ? state.values.pictureDetail : sampleTrial) / 100;
    const side = -strength / 4;
    document
        .querySelector("#sample-sharp feConvolveMatrix")
        .setAttribute("kernelMatrix", [0, side, 0, side, 1 + strength, side, 0, side, 0].join(" "));
}
function samplePage(foot) {
    const saved = state.values.pictureDetail,
        dirty = sampleTrial !== saved;
    head("Try live picture",
        sampleSplit >= 0 ? "Filter comparison" : sampleOriginal ? "Showing saved picture" : dirty ? "Showing preview" : "Current picture");
    body(stepRow("sampleDetail"));
    const actions = comparisonControls(foot, true);
    updateDivider(sampleSplit, true);
    trialActions(actions, dirty, sampleOriginal,
        () => {
            sampleSplit = -1;
            sampleOriginal = !sampleOriginal;
            render();
        },
        () => {
            sampleTrial = saved;
            sampleOriginal = false;
            render();
        },
        () => {
            setValue("pictureDetail", sampleTrial);
            goBack();
        });
}

function drawRail() {
    const host = currentHost(),
        playing = live();
    const who = el("div", "console");
    who.append(el("b", "", host?.name || "ChiakiVibe"));
    const status = el("span");
    if (playing || host) status.append(el("i", "lamp " + (playing ? "ready" : host.state)));
    status.append(document.createTextNode(playing ? "Playing" : host ? hostStatus(host) : "No console yet"));
    who.append(status);
    rail.append(who);
    const dirty = playing && liveDirty();
    if (playing) rail.append(button(dirty ? "Discard" : "Resume", "resume", "", () => send("resume")));
    for (const name of available()) {
        const b = button(sectionTitle(name), "rail-" + name, "", () => selectSection(name));
        b.dataset.section = name;
        b.setAttribute("aria-current", String(name === currentSection()));
        rail.append(b);
    }
    if (playing) {
        rail.append(
            button(state.split >= 0 ? "Play with comparison" : "Hide controls", "hide", "", hideControls),
            button("Disconnect", "disconnect", "last", () => send("disconnect")));
        return;
    }
    // A TV remote has no keys for this.
    if (tvRemote && !state.controller) return;
    const hint = el("p", "shoulders last");
    hint.append(el("kbd", "", state.controller ? "L1" : "PgUp"), el("kbd", "", state.controller ? "R1" : "PgDn"),
        document.createTextNode("Change section"));
    rail.append(hint);
}
function drawPane() {
    const opened = page();
    const foot = el("footer", "pane-foot");
    if (opened?.kind === "options") optionsPage(opened.id);
    else if (opened?.kind === "number") numberPage(opened.id);
    else if (opened?.kind === "step") stepPage(opened.id);
    else if (opened?.kind === "advanced") advancedPage();
    else if (opened?.kind === "category") categoryPage(opened.group);
    else if (opened?.kind === "routes") routesPage();
    else if (opened?.kind === "sample") samplePage(foot);
    else if (live()) livePane(liveSection);
    else if (section === "Play") playPane();
    else sectionPane(section);
    if (live())
        trialActions(comparisonControls(foot, false), liveDirty(), state.original,
            () => send("compare"), () => send("undo"), () => send("keep"));
    const help = el("p", "help");
    help.id = "help";
    help.hidden = true;
    const hints = el("p", "hints");
    const change = el("span", "hint-change");
    change.append(el("kbd", "", "‹ ›"), document.createTextNode("Change"));
    hints.append(change);
    if (!state.controller) {
        const select = el("span"), back = el("span");
        select.append(el("kbd", "", tvRemote ? "OK" : "Enter"), document.createTextNode("Select"));
        back.append(el("kbd", "", tvRemote ? "Back" : "Esc"), document.createTextNode("Back"));
        hints.append(select, back);
    }
    const shortcuts = [state.pictureShortcut, state.menuShortcut].filter(Boolean);
    if (!live() && shortcuts.length) hints.append(el("span", "end", "Live picture · " + shortcuts.join(" or ")));
    foot.append(help, hints);
    pane.append(foot);
}

function formPage() {
    const f = state.form,
        fields = f.fields || [],
        actions = f.actions || [];
    if (draftId !== f.id) {
        draftId = f.id;
        draft = {};
    }
    const panel = el("section", "form-panel");
    panel.setAttribute("aria-labelledby", "dialog-title");
    const heading = el("h1", "", f.title);
    heading.id = "dialog-title";
    panel.append(heading);
    if (f.text) panel.append(el("p", "desc", f.text));
    const form = el("form");
    form.autocomplete = "off";
    for (const field of fields) {
        if (!(field.id in draft)) draft[field.id] = String(field.value ?? field.options?.[0]?.value ?? "");
        if (field.when && !Object.entries(field.when).every(([k, v]) => draft[k] === v)) continue;
        if (field.unless && Object.entries(field.unless).every(([k, v]) => draft[k] === v)) continue;
        const block = el("div", "field"),
            label = el("label", "", field.label);
        const id = "field-" + field.id;
        label.htmlFor = id;
        block.append(label);
        if (field.type === "choice") {
            const picks = el("div", "actions");
            picks.setAttribute("role", "group");
            picks.setAttribute("aria-label", field.label);
            for (const item of field.options) {
                const b = button(item.label, id + "-" + item.value, "soft", () => {
                    draft[field.id] = item.value;
                    pendingFocus = b.dataset.key;
                    render();
                });
                b.setAttribute("aria-pressed", String(draft[field.id] === item.value));
                picks.append(b);
            }
            block.append(picks);
        } else {
            const input = el("input");
            input.type = field.type === "pin" || field.type === "secret" ? "password" : "text";
            if (field.type === "pin") input.inputMode = "numeric";
            if (field.pattern) input.pattern = field.pattern;
            input.required = !!field.required;
            input.maxLength = field.max || 2048;
            input.placeholder = field.placeholder || "";
            input.id = id;
            input.dataset.key = id;
            input.autocapitalize = "none";
            input.spellcheck = false;
            input.value = draft[field.id];
            input.oninput = () => (draft[field.id] = input.value);
            block.append(input);
        }
        form.append(block);
    }
    const buttons = el("div", f.list ? "pane-body" : "actions");
    const submit = (a) => {
        if (a.validate && !form.reportValidity()) return;
        send("form", { id: f.id, button: a.id, fields: draft });
    };
    actions.forEach((a, i) => {
        const b = f.list ? row("form-" + a.id, a.label, a.value, { select: () => submit(a) })
            : button(a.label, "form-" + a.id, i ? "soft" : "go small", () => submit(a));
        buttons.append(b);
    });
    form.onsubmit = (e) => {
        e.preventDefault();
        const action = actions.find((a) => a.validate);
        if (action) submit(action);
    };
    form.append(buttons);
    panel.append(form);
    pane.append(panel);
}

function paneDefault() {
    const opened = page();
    if (opened?.kind === "number") return "number";
    const pressed = pane.querySelector('.pane-body [aria-pressed="true"]');
    if (opened && pressed) return pressed.dataset.key;
    const first = pane.querySelector(".pane-body " + focusable.split(",").join(", .pane-body "));
    return first?.dataset.key || "back";
}
function render() {
    if (!state) return;
    const active = document.activeElement,
        previous = active?.dataset.key,
        wasInRail = rail.contains(active),
        scroll = pane.querySelector(".pane-body")?.scrollTop || 0;
    const numberField = pane.querySelector("input[data-key=number]");
    const selection =
        active?.tagName === "INPUT" && ["text", "password"].includes(active.type)
            ? [active.selectionStart, active.selectionEnd]
            : null;
    const screenChange = lastScreen !== state.screen;
    let returnFocus = "";
    if (screenChange) {
        if (state.screen === "form") formOpener = previous || "";
        if (state.screen === "picture") {
            liveSection = "Picture";
            movingLens = false;
            lastPictureControl = "";
            hiddenPanel = null;
        }
        if (state.screen !== "form" && lastScreen !== "form") pages = [];
        if (lastScreen === "form") {
            draft = {};
            draftId = "";
            returnFocus = formOpener;
        }
        lastScreen = state.screen;
    }
    if (!available().includes(currentSection())) {
        if (live()) liveSection = "Picture";
        else section = "Play";
        pages = [];
    }
    const sample = sampling();
    if (sample) sharpenSample();
    else if (!sampleFrame.hidden) useSampleSource("");
    sampleFrame.hidden = !sample;
    root.classList.toggle("sample", sample);
    root.classList.toggle("dialog", state.screen === "form");
    root.classList.toggle("live", live());
    rail.replaceChildren();
    pane.replaceChildren();
    pane.className = "";
    if (state.screen === "form") formPage();
    else {
        drawRail();
        drawPane();
    }
    const list = pane.querySelector(".pane-body");
    const fresh = pane.querySelector("input[data-key=number]");
    if (numberField && fresh && !screenChange && !pendingFocus && fresh.dataset.setting === numberField.dataset.setting)
        fresh.value = numberField.value;
    if (list && !pendingFocus && !screenChange) list.scrollTop = scroll;
    const fallback = state.screen === "form" ? pane.querySelector(focusable)?.dataset.key
        : !live() && section === "Play" && !page() ? "connect"
        : wasInRail && !page() ? "rail-" + currentSection()
        : paneDefault();
    const target = pendingFocus || (screenChange ? returnFocus : previous) || nativeReturnFocus || fallback;
    if (!focusKey(target)) focusKey(fallback) || focusKey(paneDefault());
    if (selection && document.activeElement?.dataset.key === previous)
        document.activeElement.setSelectionRange(...selection);
    document.activeElement?.scrollIntoView({ block: "nearest" });
    pendingFocus = "";
    nativeReturnFocus = "";
}

window.tvUpdate = function (next) {
    if (state && JSON.stringify(next) === JSON.stringify(state) && !nativeReturnFocus) return;
    state = next;
    render();
};
window.tvHidden = function () {
    lastScreen = "";
    state = null;
    if (pages.some((p) => p.kind === "sample")) {
        pages = [];
        sampleFrame.hidden = true;
        useSampleSource("");
    }
};
window.tvRememberPanel = function () {
    hiddenPanel = { focus: lastPictureControl, scroll: pane.querySelector(".pane-body")?.scrollTop || 0,
        number: pane.querySelector("input[data-key=number]")?.value };
};
window.tvRestorePanel = function () {
    if (!hiddenPanel || state?.screen !== "picture") return;
    const list = pane.querySelector(".pane-body");
    if (list) list.scrollTop = hiddenPanel.scroll;
    const field = pane.querySelector("input[data-key=number]");
    if (field && hiddenPanel.number !== undefined) field.value = hiddenPanel.number;
    focusKey(hiddenPanel.focus);
    hiddenPanel = null;
};

function goBack() {
    if (state.screen === "form") {
        const actions = state.form.actions || [];
        const a = actions.find((x) => x.id === "back") || actions.find((x) => x.id === "cancel");
        if (a) send("form", { id: state.form.id, button: a.id, fields: {} });
        return;
    }
    if (pages.length) {
        pendingFocus = pages.pop().opener;
        render();
        return;
    }
    const inPane = pane.contains(document.activeElement);
    if (live()) {
        if (inPane) focusKey("rail-" + liveSection);
        else hideControls();
    } else if (section === "Play") send("quit");
    else if (inPane) focusKey("rail-" + section);
    else selectSection("Play", "connect");
}
// L1/R1 change section on the launcher. During play they change the preset or method, so a
// player can compare while the sticks still move the game.
function shoulder(step) {
    if (state.screen === "form" || page()) return;
    if (!live()) {
        const names = available();
        const inRail = rail.contains(document.activeElement);
        selectSection(names[(names.indexOf(section) + step + names.length) % names.length]);
        if (!inRail) focusKey(paneDefault());
        return;
    }
    const id = liveSection === "Picture" ? "trial" : liveSection === "Motion" ? "frameMethod" : "";
    if (!id) return;
    const c = choice(id);
    const at = c.list.findIndex((o) => o.value === c.current);
    c.set(c.list[(at + step + c.list.length) % c.list.length].value);
}
function nearest(cur, controls, horizontal, sign) {
    const box = cur.getBoundingClientRect(),
        x = box.x + box.width / 2,
        y = box.y + box.height / 2;
    let best = null,
        score = Infinity;
    // A form's fields span its other controls, so nearness to a middle would skip fields and
    // prefer Cancel: among the controls directly above or below, take the closest row's first.
    const stacked = !horizontal && cur.closest("form");
    for (const other of controls) {
        if (other === cur) continue;
        const r = other.getBoundingClientRect(),
            dx = r.x + r.width / 2 - x,
            dy = r.y + r.height / 2 - y;
        const forward = (horizontal ? dx : dy) * sign;
        if (forward <= 2) continue;
        const gap = horizontal
            ? Math.max(0, box.top - r.bottom, r.top - box.bottom)
            : Math.max(0, box.left - r.right, r.left - box.right);
        const aside = stacked && !gap ? 0 : horizontal ? dy : dx;
        const distance = forward + Math.abs(aside) * 0.55 + gap * 6;
        if (distance < score) {
            score = distance;
            best = other;
        }
    }
    return best;
}
window.tvNavigate = function (key, input = "directional") {
    pictureInput = input;
    if (!state) return;
    const cur = document.activeElement;
    if (key === "PreviousSetting" || key === "NextSetting") {
        shoulder(key === "NextSetting" ? 1 : -1);
        return;
    }
    if (movingLens && live() && state.lens && cur?.dataset.key === "lens-move") {
        const steps = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] };
        if (steps[key]) {
            const [x, y] = steps[key];
            send("moveLens", { x, y });
            return;
        }
        if (key === "Enter" || key === "Escape") {
            movingLens = false;
            render();
            return;
        }
    }
    if (key === "Escape") {
        goBack();
        return;
    }
    if (key === "Menu") {
        if (state.screen === "form") return;
        if (live()) hideControls();
        else if (available().includes("Picture")) selectSection("Picture");
        return;
    }
    if (key === "Enter") {
        if (cur?.dataset.section) focusKey(paneDefault());
        else if (cur?.commit) cur.commit();
        else if (cur?.tagName === "BUTTON") cur.click();
        return;
    }
    if (!key.startsWith("Arrow")) return;
    const dir = key.slice(5),
        horizontal = dir === "Left" || dir === "Right",
        sign = dir === "Left" || dir === "Up" ? -1 : 1;
    if (horizontal && cur?.adjust) {
        cur.adjust(sign);
        return;
    }
    if (horizontal && cur?.dataset.key === "divider") {
        cur.value = Math.max(0, Math.min(100, Number(cur.value) + sign * 5));
        cur.dispatchEvent(new Event("input"));
        return;
    }
    const inRail = rail.contains(cur);
    if (horizontal && inRail) {
        if (sign > 0) focusKey(paneDefault());
        return;
    }
    // Up and down stay in their column; the rail is reached with Left or Back.
    const column = inRail ? rail : pane;
    const controls = [...column.querySelectorAll(focusable)].filter((x) => x.getClientRects().length);
    if (!controls.includes(cur)) {
        focusKey(state.screen === "form" ? controls[0]?.dataset.key : paneDefault());
        return;
    }
    // A list is walked to its end before focus leaves it: rows scrolled out of view still have
    // positions, and those can lie closer to the buttons under the list than to the next row.
    const list = !horizontal && cur.closest(".pane-body");
    const best = (list && nearest(cur, controls.filter((x) => list.contains(x)), horizontal, sign))
        || nearest(cur, controls, horizontal, sign);
    if (!best) {
        if (horizontal && sign < 0 && state.screen !== "form") focusKey("rail-" + currentSection());
        return;
    }
    if (best.dataset.section) selectSection(best.dataset.section);
    else {
        focusOn(best);
        best.scrollIntoView({ block: "nearest", inline: "nearest" });
    }
};

document.addEventListener("keydown", (e) => {
    pictureInput = "keyboard";
    if (e.repeat && ["Enter", "Escape", " "].includes(e.key)) {
        e.preventDefault();
        return;
    }
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "o" && state?.screen === "picture") {
        e.preventDefault();
        hideControls();
        return;
    }
    if (e.altKey || e.metaKey || e.ctrlKey) return;
    const typing = e.target.matches("input:not([type=range])");
    const shoulders = { "[": "PreviousSetting", "]": "NextSetting", PageUp: "PreviousSetting", PageDown: "NextSetting" };
    if (shoulders[e.key] && !typing) {
        e.preventDefault();
        if (!e.repeat) window.tvNavigate(shoulders[e.key], "keyboard");
        return;
    }
    if (["Select", "Accept", "GoBack", "BrowserBack"].includes(e.key)) {
        e.preventDefault();
        if (!e.repeat) window.tvNavigate(e.key === "Select" || e.key === "Accept" ? "Enter" : "Escape");
        return;
    }
    if (e.key === "Enter" && e.target.dataset.section) {
        e.preventDefault();
        window.tvNavigate("Enter", "keyboard");
        return;
    }
    if (e.key === "Escape" || (e.key.startsWith("Arrow") && !(typing && (e.key === "ArrowLeft" || e.key === "ArrowRight")))) {
        e.preventDefault();
        window.tvNavigate(e.key, "keyboard");
    }
});
document.addEventListener("pointerdown", () => (pictureInput = "pointer"));
document.addEventListener("focusin", (e) => {
    const key = e.target.dataset.key;
    if (state?.screen === "picture" && key && key !== "hide" && !hiddenPanel) lastPictureControl = key;
    if (movingLens && key !== "lens-move" && e.target !== document.body) movingLens = false;
    if (e.target.matches(focusable)) mark(e.target);
});
if (window.webkit?.messageHandlers?.chiaki) {
    postMessage = (message) => window.webkit.messageHandlers.chiaki.postMessage(message);
    send("ready");
} else if (window.ChiakiAndroid) {
    postMessage = (message) => window.ChiakiAndroid.post(JSON.stringify(message));
    send("ready");
} else if (window.qt?.webChannelTransport) {
    new QWebChannel(qt.webChannelTransport, (channel) => {
        postMessage = (message) => channel.objects.chiaki.post(JSON.stringify(message));
        send("ready");
    });
}
