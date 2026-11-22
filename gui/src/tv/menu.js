"use strict";

const main = document.querySelector("#content");
const nav = document.querySelector("nav");
const focusable = "button:not([disabled]),input:not([disabled])";
const groups = ["Picture", "Stream", "Sound", "Input", "Consoles", "General", "Advanced picture"];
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
    "Uses the larger FSRCNNX model when the image is enlarged enough.",
    "Uses your advanced picture settings.",
];
const presets = catalog.videoPreset.options.map((x) => x.label);

const modes = ["Fit", "Stretch", "Zoom"];
const paths = {
    picture: "M3 5h18v13H3z M8 21h8 M12 18v3",
    sound: "M3 10h4l5-5v14l-5-5H3z M16 8a6 6 0 0 1 0 8 M19 5a10 10 0 0 1 0 14",
    input: "M6 8h12c3 0 5 9 3 10-2 2-4-2-6-2H9c-2 0-4 4-6 2-2-1 0-10 3-10z M6 12h4 M8 10v4 M16 12h.1 M18 14h.1",
    play: "m8 5 11 7-11 7z",
    sliders:
        "M3 7h4m5 0h9M3 17h10m5 0h3 M12 7a2.5 2.5 0 1 1-5 0 2.5 2.5 0 1 1 5 0M18 17a2.5 2.5 0 1 1-5 0 2.5 2.5 0 1 1 5 0",
    stream: "M3 4h18v14H3z M8 21l4-5 4 5",
    compare: "M3 5h18v14H3z M12 5v14",
    next: "m9 5 7 7-7 7",
    back: "m15 5-7 7 7 7",
};
let state,
    page = "home",
    group = "Picture",
    editing = "",
    liveTab = "detail",
    selected = "";
let streamConsole = "",
    streamRoute = "Local",
    lastScreen = "",
    pendingFocus = "",
    noticeTimer;
let editorSource = "",
    nativeReturnFocus = "";

let settingsOpener = "settings-nav";
let expandedPicture = false;
let motionOpen = false;
let liveTools = false;
let sampleSplit = -1;
let sampleTrial = 0,
    sampleOriginal = false;
const sampleFrame = document.querySelector("#sample-frame");
let postMessage;
function send(action, data = {}) {
    postMessage({ action, ...data });
}
function el(tag, cls, text) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined) node.textContent = text;
    return node;
}
function icon(name) {
    const ns = "http://www.w3.org/2000/svg";
    const s = document.createElementNS(ns, "svg"),
        p = document.createElementNS(ns, "path");
    s.setAttribute("class", "glyph");
    s.setAttribute("viewBox", "0 0 24 24");
    s.setAttribute("aria-hidden", "true");
    p.setAttribute("d", paths[name]);
    s.append(p);
    return s;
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
    if (item) item.focus({ preventScroll: true });
    return !!item;
}
function route(next, focus) {
    page = next;
    editing = "";
    pendingFocus = focus || "";
    render();
}
function settings(section, opener) {
    if (page === "home") settingsOpener = opener || document.activeElement?.dataset.key || "settings-nav";
    if (group !== section) expandedPicture = false;
    group = section;
    route("settings", "group-" + section);
}
function native(next) {
    nativeReturnFocus = document.activeElement?.dataset.key || "";
    send("native", { page: next });
}
function notice(message) {
    const box = document.querySelector("#notice");
    box.textContent = message;
    clearTimeout(noticeTimer);
    noticeTimer = setTimeout(() => (box.textContent = ""), 3200);
}
window.tvNotice = (title, text) => notice([title, text].filter(Boolean).join(" · "));
function currentHost() {
    return state.hosts.find((h) => h.id === selected) || state.hosts[0];
}
function title(text, backFn) {
    const head = el("div", "heading");
    if (backFn) {
        const back = button("", "back", "back", backFn);
        back.setAttribute("aria-label", "Back");
        back.append(icon("back"), document.createTextNode(text === "Settings" ? "Play" : "Back"));
        head.append(back);
    }
    head.append(el("h1", "", text));
    return head;
}
function tile(key, label, summary, glyph, fn) {
    const b = button("", key, "tile", fn);
    const mark = el("span", "tile-icon");
    mark.append(icon(glyph));
    const copy = el("span", "tile-copy");
    copy.append(el("strong", "", label), el("small", "desc", summary));
    b.append(mark, copy, icon("next"));
    return b;
}
function home() {
    const host = currentHost();
    const hero = el("section", "hero");
    if (host?.ps5 != null) hero.classList.add(host.ps5 ? "ps5" : "ps4");
    const copy = el("div", "hero-copy"),
        status = el("p", "statusline");
    if (host) {
        status.append(
            el("span", "lamp " + host.state),
            document.createTextNode(
                host.state === "standby"
                    ? "Rest mode"
                    : host.state === "ready"
                      ? "Ready to play"
                      : host.route,
            ),
        );
        copy.append(status);
    }
    copy.append(el("h1", "", host?.name || (host ? "Your console" : "Add your console")));
    const description = host
        ? host.ps5 == null
            ? "Remote Play"
            : host.ps5
              ? "PlayStation 5"
              : "PlayStation 4"
        : state.discovery
          ? "Searching your local network. You can also add an address."
          : "Add an address or turn on console discovery.";
    copy.append(el("p", "console-meta", description));
    const actions = el("div", "selects");
    const primary = button("", "connect", "primary", () =>
        host ? send("connect", { id: host.id }) : native("add"),
    );
    primary.append(
        icon("play"),
        document.createTextNode(
            !host
                ? "Add console"
                : !host.registered
                  ? "Register console"
                  : host.state === "standby"
                    ? "Wake and connect"
                    : "Connect",
        ),
    );
    actions.append(primary);
    if (new Set(state.hosts.map((h) => h.console)).size > 1)
        actions.append(
            button("Switch console", "switch", "soft", () => route("routes", "route-" + host.id)),
        );
    copy.append(actions);
    hero.append(copy);
    const quick = el("section", "quick"),
        tiles = el("div", "tiles");
    tiles.append(
        tile("Picture settings", "Picture", valueLabel("videoPreset"), "picture", () =>
            settings("Picture", "Picture settings"),
        ),
        tile(
            "Sound",
            "Sound",
            "Volume " + Math.round((state.values.audioVolume * 100) / 128) + "%",
            "sound",
            () => settings("Sound", "Sound"),
        ),
        tile("Controls", "Controls", "Rumble · " + valueLabel("rumbleHapticsIntensity"), "input", () =>
            settings("Input", "Controls"),
        ),
    );
    quick.append(el("h2", "", "Quick settings"), tiles);
    main.append(hero, quick);
}
function nativeRow(label, key, fn) {
    const b = button("", key, "row", fn);
    b.append(el("span", "", label), el("span", "end", "›"));
    return b;
}
function options(key) {
    const rule = catalog[key];
    if (key === "decoder")
        return (state.devices[key] || []).map((v) => ({
            label:
                v === "none"
                    ? "Software"
                    : v === "auto"
                      ? "Automatic"
                      : v === "videotoolbox"
                        ? "VideoToolbox"
                        : v,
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
        (o) => !(key.startsWith("codec") && state.values.rendererBackend === 1 && o.value === 2),
    );
}
function valueLabel(key) {
    return options(key).find((o) => o.value === state.values[key])?.label ?? String(state.values[key]);
}
function openEditor(key) {
    editorSource = "set-" + key;
    editing = key;
    pendingFocus = "option-" + state.values[key];
    render();
}
function setValue(key, value) {
    send(state.screen === "picture" ? "customSetting" : "setting", { key, value });
}
function row(key) {
    const rule = catalog[key],
        b = button("", "set-" + key, "row", () => {
            if (rule.toggle) setValue(key, !state.values[key]);
            else openEditor(key);
        });
    b.append(el("span", "", rule.label));
    if (rule.toggle) {
        b.setAttribute("role", "switch");
        b.setAttribute("aria-checked", String(state.values[key]));
        b.append(el("span", "switch"));
    } else b.append(el("span", "value", valueLabel(key) + "  ›"));
    return b;
}
function detailStepper(value, change, edit) {
    const box = el("div", "stepper");
    box.setAttribute("role", "group");
    box.setAttribute("aria-label", "Fine detail");
    const less = button("−", "detail-less", "step", () => change(Math.max(0, value - 25)));
    const more = button("+", "detail-more", "step", () => change(Math.min(100, value + 25)));
    less.setAttribute("aria-label", "Decrease fine detail");
    more.setAttribute("aria-label", "Increase fine detail");
    less.disabled = value <= 0;
    more.disabled = value >= 100;
    const label = edit
        ? button(value + "%", "set-pictureDetail", "percentage", edit)
        : el("output", "percentage", value + "%");
    label.setAttribute("aria-label", "Fine detail, " + value + "%");
    box.append(less, label, more);
    return box;
}
function sampleCard() {
    const aside = el("aside", "sample-card"),
        still = el("div", "sample-still");
    const start = button("", "sample", "primary", () => {
        sampleTrial = state.values.pictureDetail;
        sampleOriginal = false;
        sampleSplit = -1;
        useSampleSource(document.querySelector("#poster").content.firstElementChild.src);
        route("sample", sampleTrial < 100 ? "detail-more" : "detail-less");
        if (!window.matchMedia("(prefers-reduced-motion: reduce)").matches) send("sample");
    });
    start.append(icon("play"), document.createTextNode("Try live picture"));
    still.append(start);
    aside.append(
        still,
        el("p", "desc", "Try fine detail on sample footage and compare it with your original picture."),
    );
    return aside;
}
function useSampleSource(src) {
    for (const image of sampleFrame.querySelectorAll("img")) {
        if (src) image.src = src;
        else image.removeAttribute("src");
    }
}
window.tvSample = function (src) {
    if (page === "sample" && state?.screen === "home") useSampleSource(src);
};
function leaveSample(keep) {
    if (keep) setValue("pictureDetail", sampleTrial);
    route("settings", "sample");
}
function updateDivider(value, sample) {
    const range = document.querySelector('[data-key="divider"]');
    if (range && value >= 0) {
        range.value = value;
        range.setAttribute("aria-valuetext", value + "% original, " + (100 - value) + "% filtered");
    }
    if (sample) {
        sampleFrame.style.setProperty("--split", Math.max(0, value) + "%");
        sampleFrame.querySelector(".sample-original").hidden = value < 0;
        sampleFrame.querySelector("#sample-divider").hidden = value < 0;
    }
}

function setSampleSplit(value) {
    const changed = (sampleSplit < 0) !== (value < 0);
    sampleSplit = value;
    if (changed) {
        sampleOriginal = false;
        render();
    }
    updateDivider(value, true);
}

window.tvDivider = function (value) {
    if (state?.screen !== "picture") return;
    const changed = (state.split < 0) !== (value < 0);
    state.split = value;
    if (changed) render();
    updateDivider(value, false);
};

function comparisonControls(container, actions, sample) {
    const value = sample ? sampleSplit : state.split;
    const enabled = value >= 0;
    const change = (percent) => sample ? setSampleSplit(percent) : send("split", { value: percent });
    const toggle = button("Compare filters", "split", "soft", () => {
        pendingFocus = enabled ? "split" : "divider";
        change(enabled ? -1 : 50);
    });
    toggle.setAttribute("aria-pressed", String(enabled));
    actions.prepend(toggle);
    if (!enabled) return;
    const row = el("label", "comparison-range");
    const range = el("input");
    range.type = "range";
    range.min = 0;
    range.max = 100;
    range.step = 1;
    range.value = value;
    range.dataset.key = "divider";
    range.setAttribute("aria-label", "Original and filtered divider");
    range.setAttribute("aria-valuetext", value + "% original, " + (100 - value) + "% filtered");
    range.oninput = () => {
        const percent = Number(range.value);
        updateDivider(percent, sample);
        change(percent);
    };
    row.append(el("span", "", "Original"), range, el("span", "", "Filtered"));
    container.append(row);
}

const sampleHandle = document.querySelector("#sample-divider");
function dragSample(event) {
    const bounds = sampleFrame.getBoundingClientRect();
    setSampleSplit(Math.max(0, Math.min(100, Math.round(100 * (event.clientX - bounds.left) / bounds.width))));
}
sampleHandle.onpointerdown = (event) => {
    sampleHandle.setPointerCapture(event.pointerId);
    dragSample(event);
};
sampleHandle.onpointermove = (event) => {
    if (sampleHandle.hasPointerCapture(event.pointerId)) dragSample(event);
};

function sample() {
    const saved = state.values.pictureDetail,
        dirty = sampleTrial !== saved;
    const strength = (sampleOriginal ? saved : sampleTrial) / 100;
    const side = -strength / 4;
    document
        .querySelector("#sample-sharp feConvolveMatrix")
        .setAttribute("kernelMatrix", [0, side, 0, side, 1 + strength, side, 0, side, 0].join(" "));
    const dock = el("section", "sample-dock");
    const head = el("div", "livehead"),
        labels = el("div");
    labels.append(
        el(
            "p",
            "desc",
            sampleSplit >= 0 ? "Filter comparison" : sampleOriginal ? "Showing saved picture" : dirty ? "Showing preview" : "Current picture",
        ),
        el("h1", "", "Fine detail"),
    );
    head.append(
        labels,
        detailStepper(sampleTrial, (value) => {
            sampleTrial = value;
            sampleOriginal = false;
            render();
        }),
    );
    const actions = pictureActions(
        dirty,
        sampleOriginal,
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
        () => leaveSample(true),
    );
    const back = button("Back to settings", "sample-back", "quiet", () => leaveSample(false));
    dock.append(head);
    comparisonControls(dock, actions, true);
    updateDivider(sampleSplit, true);
    dock.append(actions);
    main.append(back, dock);
}
function pictureActions(dirty, original, compareFn, undoFn, keepFn) {
    const actions = el("div", "liveactions");
    const compare = button("", "compare", "soft", compareFn);
    compare.append(icon("compare"), document.createTextNode(original ? "Show preview" : "Show saved"));
    compare.setAttribute("aria-pressed", String(original));
    const undo = button("Undo", "undo", "quiet", undoFn),
        keep = button("Keep", "keep", "primary", keepFn);
    compare.disabled = undo.disabled = keep.disabled = !dirty;
    actions.append(compare, undo, keep);
    return actions;
}
function section() {
    main.append(title("Settings", () => route("home", settingsOpener)));
    const layout = el("div", "settings"),
        aside = el("nav", "categories");
    aside.setAttribute("aria-label", "Settings categories");
    for (const name of groups) {
        const b = button("", "group-" + name, "groupBtn", () => settings(name));
        const glyph = { Picture: "picture", Stream: "stream", Sound: "sound", Input: "input" }[name];
        if (glyph) b.append(icon(glyph));
        b.append(document.createTextNode(name === "Input" ? "Controls" : name));
        b.setAttribute("aria-current", String(name === group));
        aside.append(b);
    }
    const body = el("section"),
        intro = el("div", "sectionhead");
    intro.append(
        el("h2", "", group === "Input" ? "Controls" : group),
        el("p", "desc", descriptions[group]),
    );
    body.append(intro);
    const list = el("div", "list");
    body.append(list);
    const host = currentHost();
    if (group === "Stream") {
        if (!streamConsole) streamConsole = host?.ps5 === false ? "PS4" : "PS5";
        const bar = el("div", "selects");
        for (const v of ["PS5", "PS4", "Local", "Remote"]) {
            const b = button(v, "stream-" + v, "chip", () => {
                if (v.startsWith("PS")) streamConsole = v;
                else streamRoute = v;
                render();
            });
            b.setAttribute("aria-pressed", String(v === streamConsole || v === streamRoute));
            bar.append(b);
        }
        body.insertBefore(bar, list);
    }
    if (group === "Consoles") {
        const b = nativeRow("Find consoles on this network", "discovery", () => send("discovery"));
        b.setAttribute("role", "switch");
        b.setAttribute("aria-checked", String(state.discovery));
        b.lastChild.replaceWith(el("span", "switch"));
        list.append(b);
        list.append(nativeRow("Add console", "add", () => native("add")));
        if (state.hosts.length > 1)
            list.append(
                nativeRow("Connection routes", "routes", () =>
                    route("routes", "route-" + currentHost().id),
                ),
            );
        if (host?.registered)
            list.append(nativeRow("Console login PIN", "pin", () => send("pin", { id: host.id })));
        if (host?.registered && host.route !== "PlayStation Network")
            list.append(nativeRow("Wake console", "wake", () => send("wake", { id: host.id })));
        if (host?.removable)
            list.append(
                nativeRow(
                    host.route === "Manual connection" ? "Remove manual address" : "Hide console",
                    "remove",
                    () => send("remove", { id: host.id }),
                ),
            );
        list.append(nativeRow("Manage paired and hidden consoles", "manage", () => native("consoles")));
    }
    const lead = [
        "videoPreset",
        "pictureDetail",
        "vSyncEnabled",
        "resolution",
        "fps",
        "bitrate",
        "codec",
        "audioVolume",
        "audioOutDevice",
        "audioInDevice",
        "keyboardEnabled",
        "mouseTouchEnabled",
        "streamMenuEnabled",
        "placeboUpscaler",
        "placeboDownscaler",
    ];
    const rank = (k) => {
        const i = lead.findIndex(
            (x) => k === x || (/^(resolution|fps|bitrate|codec)$/.test(x) && k.startsWith(x)),
        );
        return i < 0 ? 100 : i;
    };
    if (group === "Advanced picture") body.insertBefore(advancedPicker(), list);
    for (const [key, rule] of Object.entries(catalog).sort(([a], [b]) => rank(a) - rank(b))) {
        if (rule.group !== group || !(key in state.values)) continue;
        if (group === "Advanced picture" && !advancedAvailable(key, rule)) continue;
        if (key.startsWith("customResolution") && state.values.windowType !== 1) continue;
        if (/(Local|Remote)PS[45]$/.test(key) && !key.endsWith(streamRoute + streamConsole)) continue;
        if (rule.requires && !Object.entries(rule.requires).every(([k, v]) => state.values[k] === v))
            continue;
        if (group === "Picture" && key === "pictureDetail") {
            const r = el("div", "row");
            r.append(
                el("span", "", rule.label),
                detailStepper(
                    state.values[key],
                    (value) => setValue(key, value),
                    () => openEditor(key),
                ),
            );
            list.append(r);
            if (state.motion) {
                const toggle = nativeRow("Frame generation", "motion-picker", () => {
                    motionOpen = !motionOpen;
                    pendingFocus = "motion-picker";
                    render();
                });
                toggle.lastChild.textContent = state.motion.target ? state.motion.target + " fps" : "Off";
                toggle.setAttribute("aria-expanded", String(motionOpen));
                list.append(toggle);
                if (motionOpen) list.append(motionChoices());
            }
            continue;
        }
        if (group === "Picture" && !expandedPicture && !["videoPreset", "vSyncEnabled"].includes(key))
            continue;
        list.append(row(key));
    }
    if (group === "Picture") {
        if (expandedPicture) {
            const position = nativeRow("In-stream menu position", "layout", () => send("layout"));
            position.lastChild.textContent = state.side ? "Side panel" : "Bottom strip";
            list.append(position);
        }
        const more = button(
            expandedPicture ? "Fewer picture settings" : "More picture settings",
            "expand-picture",
            "quiet expand",
            () => {
                expandedPicture = !expandedPicture;
                pendingFocus = "expand-picture";
                render();
            },
        );
        more.setAttribute("aria-expanded", String(expandedPicture));
        list.append(more);
    }
    if (group === "Input")
        list.append(
            nativeRow("Keyboard bindings", "keys", () => native("keys")),
            nativeRow("Controller bindings", "controllers", () => native("controllers")),
        );
    if (group === "General")
        list.append(
            nativeRow("Profiles", "profiles", () => native("profiles")),
            nativeRow("Account, import and export", "config", () => native("config")),
        );
    main.append(aside);
    if (group === "Picture") layout.append(sampleCard());
    else {
        layout.append(intro);
        body.classList.add("controls-only");
    }
    layout.append(body);
    main.append(layout);
}
function editor() {
    const key = editing,
        rule = catalog[key],
        body = el("section", "editor"),
        list = el("div", "list");
    body.append(title(rule.label, goBack));
    if (key === "videoPreset")
        body.append(
            el("p", "desc", "During a stream, open Picture to compare these presets on the playing image."),
        );
    if (key === "rendererBackend")
        body.append(el("p", "desc", "Restart Chiaki TV to use the selected graphics backend."));
    if (rule.options || rule.devices) {
        for (const o of options(key)) {
            const b = button(o.label, "option-" + o.value, "option", () => {
                setValue(key, o.value);
                goBack();
            });
            b.setAttribute("aria-pressed", String(state.values[key] === o.value));
            list.append(b);
        }
    } else {
        const field = el("input");
        field.type = "number";
        field.min = rule.min;
        field.max = rule.max;
        field.step = rule.step;
        field.value = state.values[key];
        field.dataset.key = "number";
        field.setAttribute("aria-label", rule.label);
        const controls = el("div", "selects");
        const move = (dir) => {
            dir > 0 ? field.stepUp() : field.stepDown();
            field.reportValidity();
        };
        controls.append(
            button("−", "decrease", "soft", () => move(-1)),
            field,
            button("+", "increase", "soft", () => move(1)),
        );
        const save = () => {
            if (field.reportValidity() && field.value !== "") {
                setValue(key, Number(field.value));
                goBack();
            }
        };
        field.onkeydown = (e) => {
            if (e.key === "Enter") {
                e.preventDefault();
                save();
            }
        };
        list.append(controls, button("Save", "save", "primary", save));
    }
    body.append(list);
    main.append(body);
}
function routes() {
    main.append(title("Console connections", goBack));
    const list = el("div", "list editor");
    for (const h of state.hosts) {
        const b = button(h.name + " · " + h.route, "route-" + h.id, "option", () => {
            selected = h.id;
            route("home", "connect");
        });
        b.setAttribute("aria-pressed", String(h.id === currentHost()?.id));
        list.append(b);
    }
    main.append(list);
}
const advancedGroups = ["Scaling", "Image processing", "Display and HDR", "Gamut mapping", "Tone mapping"];
let advancedGroup = "Scaling";
function advancedCategory(key) {
    if (key.includes("ToneMapping")) return "Tone mapping";
    if (key.includes("GamutMapping")) return "Gamut mapping";
    if (key.startsWith("display") || key.includes("PeakDetection") || key.includes("ColorMapping"))
        return "Display and HDR";
    if (/scaler|Antiringing|FrameMixer/.test(key)) return "Scaling";
    return "Image processing";
}
function advancedPicker() {
    const wrap = el("div", "selects");
    for (const name of advancedGroups) {
        const b = button(name, "category-" + name, "chip", () => {
            advancedGroup = name;
            render();
        });
        b.setAttribute("aria-pressed", String(name === advancedGroup));
        wrap.append(b);
    }
    return wrap;
}
function advancedAvailable(key, rule) {
    return (
        advancedCategory(key) === advancedGroup &&
        (!rule.requires || Object.entries(rule.requires).every(([k, v]) => state.values[k] === v))
    );
}
function motionChoices() {
    const motion = state.motion;
    const panel = el("div", "motionChoices");
    const choices = el("div", "presets");
    choices.setAttribute("role", "group");
    choices.setAttribute("aria-label", "Frame generation target");
    for (const value of [0, 60, 90, 120, 240]) {
        const b = button(value ? value + " fps" : "Off", "motion-" + value, "chip", () =>
            send("frameGeneration", { value }),
        );
        b.setAttribute("aria-pressed", String(motion.target === value));
        choices.append(b);
    }
    const status = motion.status || (motion.target
        ? motion.rate ? "Output target " + motion.rate + " fps" : "Using source frames"
        : "Off");
    panel.append(choices, el("p", "desc liveNote", status + " · Display " + motion.display + " Hz"),
        el("p", "desc", "Smooths 30 fps games. Adds about 40 ms of video delay. Changes apply immediately."));
    return panel;
}
function switchTab(tab) {
    liveTab = tab;
    editing = "";
    pendingFocus = "tab-" + tab;
    render();
}
function live() {
    if (editing) {
        editor();
        return;
    }
    const head = el("div", "livehead"),
        labels = el("div");
    const dirty =
        state.customEdited ||
        state.savedZoom !== state.trialZoom ||
        state.savedDetail !== state.trialDetail ||
        state.saved !== state.trial ||
        state.savedMode !== state.trialMode;
    const status = el(
        "p",
        "desc",
        state.split >= 0 ? "Filter comparison" : state.original && dirty ? "Showing saved picture" : dirty ? "Showing preview" : "Current picture",
    );
    if (state.source?.width)
        status.textContent +=
            "  ·  " +
            state.source.width +
            " × " +
            state.source.height +
            " → " +
            state.output.width +
            " × " +
            state.output.height;
    const titles = {
        detail: "Fine detail",
        motion: "Frame generation",
        preset: "Render preset",
        mode: "Framing",
        more: "Stream controls",
        advanced: "Live picture",
    };
    status.textContent = "Live picture · " + status.textContent;
    labels.append(status, el("h1", "", titles[liveTab]));
    head.append(labels);
    if (liveTab === "detail")
        head.append(detailStepper(state.trialDetail, (value) => send("detail", { value })));
    main.append(head);
    const tabs = el("div", "liveTabs");
    for (const [id, label] of [
        ["preset", "Preset"],
        ["detail", "Fine detail"],
        ...(state.motion ? [["motion", "Motion"]] : []),
        ["mode", "Framing"],
        ["more", "More"],
    ]) {
        const b = button(label, "tab-" + id, "quiet", () => switchTab(id));
        b.setAttribute("aria-pressed", String(liveTab === id || (id === "more" && liveTab === "advanced")));
        tabs.append(b);
    }
    if (liveTools) main.append(tabs);
    if (liveTab === "motion") {
        main.append(motionChoices());
    } else if (liveTab === "advanced") {
        const intro = el("div", "sectionhead");
        intro.append(
            el("h2", "", "Advanced picture"),
            el(
                "p",
                "desc",
                "Changes preview on the stream. Keep saves them, and Undo restores the original.",
            ),
        );
        main.append(intro, advancedPicker());
        const rows = el("div", "list");
        for (const [key, rule] of Object.entries(catalog)) {
            if (rule.group === "Advanced picture" && key in state.values && advancedAvailable(key, rule))
                rows.append(row(key));
        }
        main.append(rows);
    } else if (liveTab === "more") {
        const controls = el("div", "presets"),
            volume = state.values.audioVolume;
        const down = button("Volume −", "vol-down", "soft", () =>
            send("playSetting", { key: "audioVolume", value: Math.max(0, volume - 8) }),
        );
        const up = button("Volume +", "vol-up", "soft", () =>
            send("playSetting", { key: "audioVolume", value: Math.min(128, volume + 8) }),
        );
        down.disabled = volume <= 0;
        up.disabled = volume >= 128;
        const mic = button(state.muted ? "Unmute mic" : "Mute mic", "mic", "soft", () => send("mic"));
        mic.disabled = !state.connected;
        const stats = button("Statistics", "stats", "chip", () =>
            send("playSetting", { key: "showStreamStats", value: !state.values.showStreamStats }),
        );
        stats.setAttribute("aria-pressed", String(state.values.showStreamStats));
        controls.append(
            down,
            el("span", "desc", Math.round((volume * 100) / 128) + "%"),
            up,
            mic,
            stats,
            button("Advanced picture", "advanced", "soft", () => {
                liveTab = "advanced";
                pendingFocus = "category-" + advancedGroup;
                render();
            }),
            button(state.side ? "Use bottom strip" : "Use side panel", "layout", "soft", () =>
                send("layout"),
            ),
            button("Disconnect", "disconnect", "soft", () => send("disconnect")),
        );
        main.append(controls);
    } else if (liveTab !== "detail") {
        const picks = el("div", "presets"),
            isPreset = liveTab === "preset";
        const choices = isPreset ? presets : modes;
        const current = isPreset ? state.trial : state.trialMode;
        choices.forEach((label, i) => {
            const b = button(label, "trial-" + i, "chip", () =>
                send(isPreset ? "trial" : "mode", { value: i }),
            );
            b.setAttribute("aria-pressed", String(current === i));
            picks.append(b);
        });
        if (liveTab === "mode" && state.trialMode === 2) {
            picks.append(
                button("Zoom −", "zoom-down", "soft", () =>
                    send("zoom", { value: Math.max(-1, state.trialZoom - 0.05) }),
                ),
                el("span", "desc", state.trialZoom.toFixed(2)),
                button("Zoom +", "zoom-up", "soft", () =>
                    send("zoom", { value: Math.min(4, state.trialZoom + 0.05) }),
                ),
            );
        }
        main.append(
            picks,
            el(
                "p",
                "desc liveNote",
                isPreset ? presetNotes[state.trial] : "Framing applies to this session.",
            ),
        );
    }
    const actions = pictureActions(
        dirty,
        state.original,
        () => send("compare"),
        () => send("undo"),
        () => send("keep"),
    );
    const tools = button(liveTools ? "Hide controls" : "More controls", "tools", "quiet", () => {
        liveTools = !liveTools;
        if (!liveTools) liveTab = "detail";
        pendingFocus = "tools";
        render();
    });
    tools.setAttribute("aria-expanded", String(liveTools));
    if (liveTab === "motion" && !dirty) {
        actions.replaceChildren(tools, button("Resume", "resume", "primary", () => send("resume")));
    } else {
        actions.insertBefore(tools, actions.lastChild);
        actions.insertBefore(
            button("Resume", "resume", "quiet", () => send("resume")),
            actions.lastChild,
        );
    }
    comparisonControls(main, actions, false);
    main.append(actions);
}

let draft = {},
    draftId = "";
function formPage() {
    const f = state.form,
        fields = f.fields || [],
        actions = f.actions || [];
    if (draftId !== f.id) {
        draftId = f.id;
        draft = {};
    }
    const panel = el("section", "formPanel");
    panel.setAttribute("aria-labelledby", "dialog-title");
    const heading = el("h1", "", f.title);
    heading.id = "dialog-title";
    panel.append(heading);
    if (f.text) panel.append(el("p", "formText", f.text));
    const form = el("form", "formBody");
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
            const options = el("div", "selects");
            options.setAttribute("role", "group");
            options.setAttribute("aria-label", field.label);
            for (const item of field.options) {
                const b = button(item.label, id + "-" + item.value, "chip", () => {
                    draft[field.id] = item.value;
                    pendingFocus = b.dataset.key;
                    render();
                });
                b.setAttribute("aria-pressed", String(draft[field.id] === item.value));
                options.append(b);
            }
            block.append(options);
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
    const buttons = el("div", f.list ? "list" : "selects");
    const submit = (a) => {
        if (a.validate && !form.reportValidity()) return;
        send("form", { id: f.id, button: a.id, fields: draft });
    };
    actions.forEach((a, i) => {
        const b = button(a.label, "form-" + a.id, f.list ? "row" : i ? "soft" : "primary", () => submit(a));
        if (a.value !== undefined) b.append(el("span", "value", a.value));
        buttons.append(b);
    });
    form.onsubmit = (e) => {
        e.preventDefault();
        const action = actions.find((a) => a.validate);
        if (action) submit(action);
    };
    form.append(buttons);
    panel.append(form);
    main.append(panel);
}

function render() {
    if (!state) return;
    const active = document.activeElement,
        previous = active?.dataset.key,
        beforeScroll = window.scrollY;
    const selection =
        active?.tagName === "INPUT" && ["text", "password"].includes(active.type)
            ? [active.selectionStart, active.selectionEnd]
            : null;
    const screenChange = lastScreen !== state.screen;
    if (screenChange) {
        if (state.screen === "picture") {
            liveTab = "detail";
            liveTools = false;
            editing = "";
        }
        if (lastScreen === "form") {
            draft = {};
            draftId = "";
        }
        lastScreen = state.screen;
    }
    if (screenChange && state.screen !== "home" && page === "sample") page = "settings";
    const sampling = state.screen === "home" && page === "sample";
    document.body.classList.toggle("home", state.screen === "home" && page === "home" && !editing);
    document.body.classList.toggle("sample", sampling);
    if (!sampling && !sampleFrame.hidden) useSampleSource("");
    sampleFrame.hidden = !sampling;
    document.body.classList.toggle("dialog", state.screen === "form");
    document.body.classList.toggle("live", state.screen === "picture");
    document.body.classList.toggle("side", state.screen === "picture" && state.side);
    document.querySelector("#home-nav").setAttribute("aria-current", page === "home" ? "page" : "false");
    document
        .querySelector("#settings-nav")
        .setAttribute("aria-current", page === "settings" ? "page" : "false");
    document.querySelector("#foot span").textContent = state.menuShortcut
        ? "In stream · " + state.menuShortcut + " opens Picture"
        : "In stream · Move to the upper-right corner for Picture";
    main.replaceChildren();
    if (state.screen === "form") formPage();
    else if (state.screen === "picture") live();
    else if (sampling) sample();
    else if (editing) editor();
    else if (page === "home") home();
    else if (page === "routes") routes();
    else section();
    const fallback =
        state.screen === "form"
            ? main.querySelector(focusable)?.dataset.key
            : state.screen === "picture"
              ? liveTab === "detail"
                  ? state.trialDetail < 100
                      ? "detail-more"
                      : "detail-less"
                  : "tools"
              : sampling
                ? sampleTrial < 100
                    ? "detail-more"
                    : "detail-less"
                : editing
                  ? catalog[editing].options || catalog[editing].devices
                      ? "option-" + state.values[editing]
                      : "number"
                  : page === "home"
                    ? "connect"
                    : "back";
    const target = pendingFocus || (screenChange ? "" : previous) || nativeReturnFocus || fallback;
    if (!focusKey(target)) {
        const opposite = { "detail-more": "detail-less", "detail-less": "detail-more" }[target];
        if (!opposite || !focusKey(opposite)) focusKey(fallback);
    }
    if (selection && document.activeElement?.dataset.key === previous)
        document.activeElement.setSelectionRange(...selection);
    if (pendingFocus || screenChange) {
        document.activeElement?.scrollIntoView({ block: "nearest" });
    } else window.scrollTo(0, beforeScroll);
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
    if (page === "sample") {
        page = "settings";
        sampleFrame.hidden = true;
        useSampleSource("");
    }
};
function goBack() {
    if (state.screen === "form") {
        const actions = state.form.actions || [];
        const a = actions.find((x) => x.id === "back") || actions.find((x) => x.id === "cancel");
        if (a) send("form", { id: state.form.id, button: a.id, fields: {} });
        return;
    }
    if (state.screen === "picture") {
        if (editing) {
            editing = "";
            pendingFocus = editorSource;
            render();
        } else if (liveTab === "advanced") switchTab("more");
        else send("resume");
        return;
    }
    if (editing) {
        editing = "";
        pendingFocus = editorSource;
        render();
        return;
    }
    if (page === "sample") {
        leaveSample(false);
        return;
    }
    if (page === "routes") {
        route("home", "connect");
        return;
    }
    if (page !== "home") route("home", settingsOpener);
    else send("quit");
}
window.tvNavigate = function (key) {
    if (!state) return;
    document.body.classList.add("directional");
    if (key === "Escape") {
        goBack();
        return;
    }
    if (key === "Menu") {
        if (state.screen === "form") return;
        if (state.screen === "picture") send("resume");
        else settings("Picture");
        return;
    }
    const cur = document.activeElement;
    if (key === "Enter") {
        if (cur?.tagName === "BUTTON") cur.click();
        return;
    }
    if (!key.startsWith("Arrow")) return;
    const dir = key.slice(5),
        horizontal = dir === "Left" || dir === "Right",
        sign = dir === "Left" || dir === "Up" ? -1 : 1;
    if (horizontal && cur?.dataset.key === "divider") {
        cur.value = Math.max(0, Math.min(100, Number(cur.value) + sign * 5));
        cur.dispatchEvent(new Event("input"));
        return;
    }
    const controls = [...document.querySelectorAll(focusable)].filter((x) => x.getClientRects().length);
    if (!controls.includes(cur)) {
        controls[0]?.focus();
        return;
    }
    const box = cur.getBoundingClientRect(),
        x = box.x + box.width / 2,
        y = box.y + box.height / 2;
    let best = null,
        score = Infinity;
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
        const distance = forward + Math.abs(horizontal ? dy : dx) * 0.55 + gap * 6;
        if (distance < score) {
            score = distance;
            best = other;
        }
    }
    if (best) {
        best.focus({ preventScroll: true });
        best.scrollIntoView({ block: "nearest", inline: "nearest" });
    }
};
for (const btn of nav.querySelectorAll("button")) {
    btn.prepend(icon(btn.dataset.page === "home" ? "play" : "sliders"));
    btn.dataset.key = btn.id;
    btn.onclick = () =>
        btn.dataset.page === "home" ? route("home", "connect") : settings(group, "settings-nav");
}
document.addEventListener("keydown", (e) => {
    if (e.repeat && ["Enter", "Escape", " "].includes(e.key)) {
        e.preventDefault();
        return;
    }
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "o" && state?.screen === "picture") {
        e.preventDefault();
        send("resume");
        return;
    }
    if (e.altKey || e.metaKey || e.ctrlKey) return;
    if (["Select", "Accept", "GoBack", "BrowserBack"].includes(e.key)) {
        e.preventDefault();
        if (!e.repeat) window.tvNavigate(e.key === "Select" || e.key === "Accept" ? "Enter" : "Escape");
        return;
    }
    if (
        e.key === "Escape" ||
        (e.key.startsWith("Arrow") &&
            !(e.target.matches("input") && (e.key === "ArrowLeft" || e.key === "ArrowRight")))
    ) {
        e.preventDefault();
        window.tvNavigate(e.key);
    }
});
document.addEventListener("pointerdown", () => document.body.classList.remove("directional"));
let lastHeight = 0;
new ResizeObserver(() => {
    if (state?.screen !== "picture" || state.side) {
        lastHeight = 0;
        return;
    }
    const height = Math.ceil(main.getBoundingClientRect().height) + 2;
    if (height !== lastHeight) {
        lastHeight = height;
        send("height", { value: height });
    }
}).observe(main);
if (window.webkit?.messageHandlers?.chiaki) {
    postMessage = (message) => window.webkit.messageHandlers.chiaki.postMessage(message);
    send("ready");
} else if (window.qt?.webChannelTransport) {
    new QWebChannel(qt.webChannelTransport, (channel) => {
        postMessage = (message) => channel.objects.chiaki.post(JSON.stringify(message));
        send("ready");
    });
}
