// SPDX-License-Identifier: GPL-2.0-only
'use strict';

const display = document.querySelector('#screen');
const keys = document.querySelector('#keys');
const cursor = document.querySelector('#cursor');
const painted = [];
let paneLayout;
const dirty = new Map();
let nextFrame, animation;
// Apple window corners can clip the mode label. Fit one extra cell into
// the last row only; keep the terminal dimensions and copied text intact.
const inset = /^(Mac|iPhone|iPad|iPod)/.test(navigator.platform) ? 1 : 0;
let bottomScale = 1;
let panes = [], copyEnabled = true;
const statusLine = document.querySelector('#status');
const measure = document.querySelector('#measure');
let token = location.hash.slice(1) || history.state?.terminal;
// Keep the link credential out of the visible address and copied URLs.
if (location.hash) history.replaceState({terminal: token}, '', '/');
const palette = ['#191c22', '#ff7275', '#8ad69c', '#f7cb76', '#7baaff', '#c693ec', '#65cbd2',
    '#d5d9de', '#858e99', '#ff9391', '#a8eeb0', '#ffe49a', '#a7c8ff', '#e3b2fb', '#9de3eb', '#fff'];
const levels = [0, 95, 135, 175, 215, 255];
let view = '', vim = false, mouse = false, closed = false;
let cellWidth, cellHeight, dimensions, viewport, gridColumns;

function color(value, fallback) {
    if (!value) return fallback;
    if (value >= 0x1000000) return '#' + value.toString(16).slice(1);
    const n = value - 1;
    if (n < 16) return palette[n];
    if (n >= 232) {
        const grey = 8 + (n - 232) * 10;
        return `rgb(${grey},${grey},${grey})`;
    }
    const cube = n - 16;
    return `rgb(${levels[Math.floor(cube/36)]},${levels[Math.floor(cube/6)%6]},${levels[cube%6]})`;
}

function runText(cells, i) {
    return cells[i + 1] & 65536 ? ' '.repeat(cells[i]) : cells[i + 4];
}

// Opacity on thousands of individual dividers creates expensive compositing
// groups. Blend each dim color against the terminal background instead.
function dim(value) {
    return `color-mix(in srgb, ${value} 67%, var(--bg))`;
}

function drawRow(cells) {
    const index = cells[0], old = painted[index];
    const row = display.children[index];
    let span = row.firstChild;
    // One row crosses many panes. Reuse its runs, including their text nodes,
    // rather than rebuilding every pane when one clock or prompt changes.
    for (let i = 1; i < cells.length; i += 5) {
        const width = cells[i], style = cells[i + 1];
        if (!span) {
            span = document.createElement('span');
            span.append(document.createTextNode(''));
            row.append(span);
        }
        if (!old || width !== old[i]) span.style.width = `calc(var(--w) * ${width})`;
        if (!old || style !== old[i + 1] || cells[i + 2] !== old[i + 2] ||
            cells[i + 3] !== old[i + 3]) {
            const fg = color(cells[i + 2], 'var(--fg)');
            const bg = color(cells[i + 3], 'var(--bg)');
            const front = style & 8 ? bg : fg, back = style & 8 ? fg : bg;
            span.style.color = style & 65536 ? 'transparent' : style & 2 ? dim(front) : front;
            span.style.backgroundColor = style & 2 ? dim(back) : back;
            span.style.fontWeight = style & 1 ? 'bold' : '';
            span.style.fontStyle = style & 256 ? 'italic' : '';
            span.style.textDecoration = style & 131072 ? 'line-through' :
                style & 4 ? style & 262144 ? 'underline double' : 'underline' : '';
        }
        if (!old || cells[i + 4] !== old[i + 4] || width !== old[i] ||
            ((style ^ old[i + 1]) & 65536)) span.firstChild.data = runText(cells, i);
        span = span.nextSibling;
    }
    while (span) {
        const next = span.nextSibling;
        span.remove();
        span = next;
    }
    painted[index] = cells;
}

// Expand only the rows being copied. Runs are ASCII or a single grapheme
// with continuation cells. Never expose concealed text to the clipboard.
function copyCells(cells) {
    const line = [];
    for (let i = 1; cells && i < cells.length; i += 5) {
        const text = runText(cells, i);
        if (/^[\x20-\x7e]*$/.test(text)) line.push(...text);
        else {
            line.push(text);
            for (let j = 1; j < cells[i]; j++) line.push('');
        }
    }
    return line;
}

// A wire update is a delta. Keep the latest version of *each* row and
// one cursor/layout until the browser is ready, even in a background tab.
function draw(frame) {
    if (closed) return;
    if (!nextFrame) animation = requestAnimationFrame(present);
    else if (frame[0] !== nextFrame[0] || frame[1] !== nextFrame[1]) dirty.clear();
    nextFrame = frame.slice(0, 6);
    for (let i = 6; i < frame.length; i++) dirty.set(frame[i][0], frame[i]);
}

// A mirrored terminal keeps its own geometry. Use the same cell size for
// drawing and pointer events without measuring the DOM during a repaint.
function scaleGrid(rows, cols) {
    const scale = Math.min(1, viewport.cols / cols, viewport.rows / rows);
    cellWidth = viewport.width * scale;
    cellHeight = viewport.height * scale;
    document.body.style.setProperty('--w', `${cellWidth}px`);
    document.body.style.setProperty('--h', `${cellHeight}px`);
    display.style.fontSize = `${scale}em`;
}

function present() {
    const [rows, cols, y, x, tracking, layout] = nextFrame;
    nextFrame = null;
    if (rows !== painted.length || cols !== gridColumns) scaleGrid(rows, cols);
    if (inset && cols !== gridColumns) {
        bottomScale = cols / (cols + inset);
        display.style.setProperty('--bottom', `scaleX(${bottomScale}) translateX(var(--w))`);
    }
    gridColumns = cols;
    painted.length = rows;
    if (paneLayout !== layout) {
        const [policy, ...areas] = layout.split(';');
        copyEnabled = policy !== '0';
        panes = areas.map(area => area.split(',').map(Number));
        paneLayout = layout;
    }
    mouse = !!tracking;
    while (display.childElementCount > rows) display.lastChild.remove();
    while (display.childElementCount < rows) display.append(document.createElement('div'));
    for (const row of dirty.values()) drawRow(row);
    dirty.clear();
    cursor.hidden = y < 0;
    if (y >= 0) {
        const bottom = inset && y === rows - 1;
        const scale = bottom ? bottomScale : 1;
        const left = (x + (bottom ? inset : 0)) * scale;
        keys.style.width = cursor.style.width = `calc(var(--w) * ${scale})`;
        keys.style.left = cursor.style.left = `calc(var(--w) * ${left})`;
        keys.style.top = cursor.style.top = `calc(var(--h) * ${y})`;
    }
    if (statusLine.textContent === 'Connecting…') statusLine.hidden = true;
}

function fit() {
    const box = measure.getBoundingClientRect();
    const width = box.width / measure.textContent.length, height = display.clientHeight;
    const cols = Math.max(1, Math.floor(display.clientWidth / width));
    const rows = Math.max(1, Math.floor(height / box.height));
    // Distribute the spare pixels so the status row meets the bottom edge.
    viewport = {rows, cols, width, height: height / rows};
    scaleGrid(painted.length || rows, gridColumns || cols);
    const size = `${rows} ${cols}`;
    if (view && dimensions !== size) {
        drag = null;
        send('/size', size);
    }
    dimensions = size;
    return size;
}

// Browser preference only. Keep the dialog outside the input stream and
// remeasure real glyphs before negotiating a new grid with the host.
const font = document.querySelector('#font');
const pixels = document.querySelector('#pixels');
const fontKey = 'snajpagent.fontSize';
try {
    pixels.value = localStorage.getItem(fontKey) || '';
    if (pixels.validity.valid) document.body.style.fontSize = `${pixels.valueAsNumber}px`;
} catch { /* Storage can be disabled. */ }

function setFont(size) {
    drag = null;
    if (!size) {
        font.returnValue = 'cancel';
        pixels.value = parseFloat(getComputedStyle(document.body).fontSize);
        font.showModal();
        pixels.select();
        return;
    }
    pixels.value = size;
    if (!pixels.validity.valid) return;
    document.body.style.fontSize = `${size}px`;
    try { localStorage.setItem(fontKey, pixels.value); } catch { /* This tab only. */ }
    fit();
}

font.addEventListener('close', () => {
    if (font.returnValue === 'apply') setFont(pixels.valueAsNumber);
    if (!closed) keys.focus({preventScroll:true});
});
document.querySelector('#reset').addEventListener('click', () => {
    pixels.value = '15';
    pixels.select();
});

function finish(message) {
    if (nextFrame) {
        cancelAnimationFrame(animation);
        present();
    }
    if (font.open) font.close('cancel');
    releaseAudio();
    view = '';
    drag = null;
    closed = true;
    cursor.hidden = true;
    keys.disabled = true;
    statusLine.textContent = message;
    statusLine.hidden = false;
}

async function post(path, body, stream, credential = token) {
    const headers = {Authorization: 'Bearer ' + credential};
    if (stream) headers['X-Audio'] = stream;
    if (view) headers['X-View'] = view;
    const response = await fetch(path, {method: 'POST', headers, body,
        credentials: 'omit', redirect: 'error', cache: 'no-store'});
    if (!response.ok) throw new Error('Terminal request declined');
    return response;
}

// A device belongs to this view and this activation only. Opening a link,
// reloading a tab or receiving a terminal command never grants microphone use.
const audioButton = document.querySelector('#audio');
let device;
function releaseAudio(notify = false) {
    const d = device;
    if (!d) return;
    device = null;
    audioButton.hidden = true;
    d.media?.getTracks().forEach(t => t.stop());
    d.node?.disconnect();
    d.ctx?.close().catch(() => {});
    if (notify) post('/audio', '', d.stream).catch(() => {});
}
function audioError(d, message) {
    if (d !== device) return;
    releaseAudio(true);
    statusLine.textContent = message;
    statusLine.hidden = false;
}
async function exchange(d, input) {
    // Never queue capture behind a slow device or replay old audio after a stall.
    if (device !== d || d.pending) return;
    d.pending = true;
    try {
        const block = new DataView(new ArrayBuffer(4 + 512 * 2));
        block.setUint32(0, d.gate, true);
        if (d.capture && !(d.gate & 1)) {
            for (let i = 0; i < input.length; ++i)
                block.setInt16(4 + i * 2, Math.max(-1, Math.min(1, input[i])) * 32767, true);
        }
        const response = await post('/audio', block.buffer, d.stream);
        const pcm = new DataView(await response.arrayBuffer());
        if (d !== device) return;
        d.gate = pcm.getUint32(0, true);
        if (d.capture) {
            const track = d.media.getAudioTracks()[0];
            if (track.enabled !== !(d.gate & 1)) track.enabled = !(d.gate & 1);
        }
        if (d.play) {
            const ctx = d.ctx;
            const buffer = ctx.createBuffer(1, 512, 24000);
            const output = buffer.getChannelData(0);
            for (let i = 0; i < output.length; ++i)
                output[i] = pcm.getInt16(4 + i * 2, true) / 32768;
            const source = ctx.createBufferSource();
            source.buffer = buffer;
            source.connect(ctx.destination);
            if (!d.next || d.next < ctx.currentTime || d.next > ctx.currentTime + 0.12)
                d.next = ctx.currentTime + 0.035;
            source.start(d.next);
            d.next += buffer.duration;
        }
    } catch { audioError(d, 'Browser audio disconnected.'); }
    finally { d.pending = false; }
}
async function enableAudio(d) {
    try {
        const ctx = d.ctx = new AudioContext({sampleRate:24000});
        await ctx.resume();
        if (device !== d) return;
        if (ctx.sampleRate !== 24000) throw new Error();
        if (d.capture) {
            const media = await navigator.mediaDevices.getUserMedia({audio:{echoCancellation:true}});
            if (device !== d) {
                media.getTracks().forEach(t => t.stop());
                return;
            }
            d.media = media;
            const track = media.getAudioTracks()[0];
            track.onended = () => audioError(d, 'Browser microphone disconnected.');
            track.enabled = false;
            d.source = ctx.createMediaStreamSource(media);
        }
        d.node = ctx.createScriptProcessor(512, d.capture ? 1 : 0, 1);
        d.source?.connect(d.node);
        d.node.onaudioprocess = e => exchange(d, d.capture && e.inputBuffer.getChannelData(0));
        d.node.connect(ctx.destination);
        audioButton.textContent = d.capture ? 'Disconnect microphone' : 'Stop playback';
    } catch { audioError(d, 'Browser audio unavailable. Check site permissions and try again.'); }
}
function audioRequest({audio, stream}) {
    releaseAudio();
    if (!audio) return;
    device = {stream, capture:audio & 1, play:audio & 2, gate:1, next:0};
    audioButton.textContent = device.capture ? 'Enable microphone' : 'Enable playback';
    audioButton.hidden = false;
}
audioButton.addEventListener('click', () => {
    keys.focus({preventScroll:true});
    if (device?.ctx) releaseAudio(true);
    else if (device) {
        audioButton.textContent = 'Cancel audio';
        enableAudio(device);
    }
});
window.addEventListener('pagehide', () => releaseAudio(true));

// Keep edits ordered even when a paste spans several PTY writes. Never retry input.
let pending = Promise.resolve(), tail;
function send(path, body, kind) {
    if (closed || !view) return;
    statusLine.hidden = true;
    // Only the unsent tail can change. Edits, clicks, resize and reconnect
    // seal a batch. Keep wheel order and coordinates: a reversal at the
    // edge of scrollback is not equivalent to adding the deltas together.
    if (kind && tail?.kind === kind && tail.path === path && tail.lease === ticket) {
        if (kind === 'move') tail.body = body;
        else {
            if (tail.steps.length === 256) tail.steps.shift();
            tail.steps.push(body);
        }
        return;
    }
    const lease = ticket;
    const item = tail = {kind, path, lease, body};
    if (kind === 'wheel') {
        item.steps = [body];
        // Start the short collection window now, not after a slow request.
        item.ready = new Promise(resolve => setTimeout(resolve, 12));
    }
    pending = pending.then(async () => {
        if (item.ready) await item.ready;
        if (tail === item) tail = null;
        if (view && lease === ticket) {
            const data = item.steps ? item.steps.join(path === '/scroll' ? ',' : '') : item.body;
            await post(path, data);
        }
    }).catch(() => {
        if (view && lease === ticket) finish('Input interrupted. Reload to reconnect.');
    });
}
function write(data) { if (data) send('/input', data); }

const arrows = {ArrowUp:'A', ArrowDown:'B', ArrowRight:'C', ArrowLeft:'D', Home:'H', End:'F'};
const special = {Insert:2, Delete:3, PageUp:5, PageDown:6};
function key(e) {
    const k = e.key;
    if (e.isComposing || e.keyCode === 229 || e.metaKey || e.getModifierState('AltGraph')) return;
    if (k === 'Escape' || (e.ctrlKey && k === '[')) return vim ? '\x1b[27u' : '\x1b';
    if (k === 'F2') return '\x17'; // Ctrl-W when the browser reserves the chord.
    if (k === 'Tab') return e.shiftKey ? '\x1b[Z' : '\t';
    if (k === 'Enter') return e.altKey ? '\x1b\r' : '\r';
    if (k === 'Backspace') return e.altKey ? '\x1b\x7f' : '\x7f';
    const mod = 1 + Number(e.shiftKey) + 2 * e.altKey + 4 * e.ctrlKey;
    if (Object.hasOwn(arrows, k)) return '\x1b[' + (mod === 1 ? '' : `1;${mod}`) + arrows[k];
    if (Object.hasOwn(special, k)) return '\x1b[' + special[k] + (mod === 1 ? '' : `;${mod}`) + '~';
    if (/^F[134]$/.test(k)) return '\x1bO' + 'PQRS'[Number(k[1]) - 1];
    if (k.length !== 1) return;
    if (e.ctrlKey) {
        if (k.toLowerCase() === 'v' || (k.toLowerCase() === 'c' && !getSelection().isCollapsed))
            return;
        if (k === ' ') return '\0';
        const code = k.toUpperCase().charCodeAt(0);
        if (code >= 64 && code <= 95) return String.fromCharCode(code - 64);
    }
    if (e.altKey && k.charCodeAt(0) < 128) return '\x1b' + k;
}

window.addEventListener('keydown', e => {
    if (!view || closed || font.open || e.defaultPrevented) return;
    drag = null;
    // A standalone session has no Ex command line.
    if (!vim && e.ctrlKey && e.shiftKey && e.key === ' ' && !e.isComposing) {
        e.preventDefault();
        setFont(0);
        return;
    }
    if (device && e.key === 'F8') { e.preventDefault(); audioButton.click(); return; }
    const bytes = key(e);
    if (bytes !== undefined) {
        e.preventDefault();
        write(bytes);
    } else if (document.activeElement !== keys && !e.metaKey && !e.ctrlKey && e.key.length === 1) {
        keys.focus({preventScroll: true});
    }
}, true);

// Let the platform perform text entry, including dead keys and IME composition.
function commitText() {
    write(keys.value);
    keys.value = '';
}
keys.addEventListener('input', e => { if (!e.isComposing) commitText(); });
keys.addEventListener('compositionend', () => queueMicrotask(commitText));
window.addEventListener('paste', e => {
    if (!view || closed || font.open || !e.clipboardData) return;
    e.preventDefault();
    const text = e.clipboardData.getData('text/plain').replace(/\r\n?/g, '\n')
        .replace(/[\x00-\x08\x0b-\x1f\x7f]/g, '');
    if (!text) return;
    if (new TextEncoder().encode(text).length > 1024 * 1024) {
        statusLine.textContent = 'Paste exceeds 1 MiB. Paste a smaller selection.';
        statusLine.hidden = false;
        return;
    }
    write('\x1b[200~' + text + '\x1b[201~');
});

let drag = null;
function position(e) {
    const y = Math.max(0, Math.floor(e.clientY / cellHeight));
    let x = e.clientX / cellWidth;
    if (y === painted.length - 1) x = x / bottomScale - inset;
    return [Math.max(0, Math.floor(x)), y];
}
function pointer(e, button, release = false) {
    const [x, y] = position(e);
    if (button === 32 && x === drag.x && y === drag.y) return;
    if (drag) { drag.x = x; drag.y = y; }
    const kind = button === 32 ? 'move' : button >= 64 ? 'wheel' : undefined;
    send('/input', `\x1b[<${button};${x + 1};${y + 1}${release ? 'm' : 'M'}`, kind);
}

// Snapshot the painted cells on press. Streaming output, focus changes and
// an adjacent split must never contribute new text to a drag in progress.
function selected(e) {
    const [left, top, width, height] = drag.pane;
    const [x, y] = position(e);
    const end = Math.min(height - 1, Math.max(0, y - top)) * width +
        Math.min(width - 1, Math.max(0, x - left));
    const first = Math.min(drag.start, end);
    const last = Math.max(drag.start, end);
    if (first === last) return '';
    const result = [];
    for (let at = Math.floor(first / width); at <= Math.floor(last / width); at++) {
        const line = copyCells(drag.lines[top + at]);
        let from = left + Math.max(0, first - at * width);
        const to = left + Math.min(width, last - at * width + 1);
        while (from > left && line[from] === '') from--;
        result.push(line.slice(from, to).join('').trimEnd());
    }
    return result.join('\n');
}
async function copy(text) {
    if (!copyEnabled || !text || !text.trim()) return;
    try {
        if (navigator.clipboard?.writeText) {
            await navigator.clipboard.writeText(text);
            return;
        }
        // Plain HTTP may expose only the synchronous, user-initiated Copy
        // command. Supply the selected cells without refocusing the editor.
        let supplied = false;
        const provide = e => {
            e.preventDefault();
            e.clipboardData.setData('text/plain', text);
            supplied = true;
        };
        document.addEventListener('copy', provide);
        try {
            if (document.execCommand('copy') && supplied) return;
        } finally {
            document.removeEventListener('copy', provide);
        }
    } catch { /* The browser denied the copy. */ }
    statusLine.textContent = 'Clipboard blocked. Allow clipboard access or Shift-drag to copy.';
    statusLine.hidden = false;
}
display.addEventListener('mousedown', e => {
    if (closed || e.button !== 0 || !mouse || e.shiftKey) return;
    e.preventDefault();
    // Clearing an already collapsed range drops the WebKit textarea caret.
    if (!getSelection().isCollapsed) getSelection().removeAllRanges();
    keys.focus({preventScroll:true});
    const [x, y] = position(e);
    const pane = panes.find(([l, t, w, h]) => x >= l && x < l + w && y >= t && y < t + h);
    drag = {pane, lines: painted.slice(), start: pane && (y - pane[1]) * pane[2] + x - pane[0]};
    pointer(e, 0);
});
window.addEventListener('mousemove', e => { if (drag && e.buttons === 1) pointer(e, 32); });
window.addEventListener('mouseup', e => {
    if (closed || font.open || e.button !== 0) return;
    if (drag) {
        pointer(e, 0, true);
        if (drag.pane) copy(selected(e));
    } else if (display.contains(getSelection().anchorNode) && !getSelection().isCollapsed) {
        copy(getSelection().toString());
    }
    drag = null;
    if (getSelection().isCollapsed) keys.focus({preventScroll:true});
});
display.addEventListener('wheel', e => {
    if (e.ctrlKey || !e.deltaY || !view || closed) return;
    e.preventDefault();
    drag = null;
    if (mouse) pointer(e, e.deltaY < 0 ? 64 : 65);
    else send('/scroll', e.deltaY < 0 ? '3' : '-3', 'wheel');
}, {passive:false});
window.addEventListener('focus', () => keys.focus({preventScroll:true}));
window.addEventListener('blur', () => { drag = null; });

// Keep the return key in this page only. A copy of the old launch URL cannot
// revive a terminal, and a different service on the port sees only a random tag.
let ticket;
async function readDisplay(response) {
    ticket = response.headers.get('X-Return');
    token = response.headers.get('X-Terminal');
    history.replaceState({terminal: token}, '', '/');
    view = response.headers.get('X-View');
    vim = response.headers.get('X-Vim') === '1';
    if (vim) document.title = 'snajpagent vm';
    statusLine.textContent = 'Connecting…';
    closed = keys.disabled = false;
    keys.focus({preventScroll:true});
    const reader = response.body.getReader(), decoder = new TextDecoder();
    let buffer = '';
    while (!closed) {
        const {value, done} = await reader.read();
        if (done) break;
        buffer += decoder.decode(value, {stream:true});
        let at;
        while ((at = buffer.indexOf('\n')) >= 0) {
            const frame = JSON.parse(buffer.slice(0, at));
            if (Array.isArray(frame)) draw(frame);
            else if (Object.hasOwn(frame, 'fontsize')) setFont(frame.fontsize);
            else audioRequest(frame);
            buffer = buffer.slice(at + 1);
        }
    }
}

async function start() {
    if (!/^[0-9a-f]{32}$/.test(token)) return finish('Open the complete private terminal link.');
    new ResizeObserver(fit).observe(display);
    let response = await post('/open', fit());
    for (;;) {
        try { await readDisplay(response); } catch { /* Lost display stream. */ }
        finish('Terminal disconnected. Waiting for resume…');
        if (!/^[0-9a-f]{96}$/.test(ticket)) return;
        let delay = 300;
        for (;;) {
            await new Promise(resolve => setTimeout(resolve, delay));
            delay = Math.min(2000, delay * 2);
            let proof;
            try {
                const probe = await post('/probe', '', null, ticket.slice(0, 32));
                proof = await probe.text();
            } catch (error) {
                if (error instanceof TypeError) continue; // Listener not running yet.
                return finish('Display replaced. Open the current private link.');
            }
            if (proof !== ticket.slice(32, 64)) return finish('Open the current private link.');
            response = await post('/resume', fit(), null, ticket.slice(64));
            break;
        }
    }
}
start().catch(() => finish('Cannot connect. Check the private link and reload.'));
