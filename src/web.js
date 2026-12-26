// SPDX-License-Identifier: GPL-2.0-only
'use strict';

const display = document.querySelector('#screen');
const keys = document.querySelector('#keys');
const cursor = document.querySelector('#cursor');
const border = document.querySelector('#focus');
const lines = [];
let panes = [], copyEnabled = true;
const statusLine = document.querySelector('#status');
const measure = document.querySelector('#measure');
const token = location.hash.slice(1) || history.state?.terminal;
// Keep the link credential out of the visible address and copied URLs.
if (location.hash) history.replaceState({terminal: token}, '', '/');
const palette = ['#191c22', '#ff7275', '#8ad69c', '#f7cb76', '#7baaff', '#c693ec', '#65cbd2',
    '#d5d9de', '#858e99', '#ff9391', '#a8eeb0', '#ffe49a', '#a7c8ff', '#e3b2fb', '#9de3eb', '#fff'];
const levels = [0, 95, 135, 175, 215, 255];
let view = '', vim = false, mouse = false, closed = false;
let cellWidth, cellHeight, dimensions;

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

function drawRow([index, ...cells]) {
    const fragment = document.createDocumentFragment();
    const line = [];
    lines[index] = line;
    for (let i = 0; i < cells.length; i += 5) {
        const [width, style, fg, bg, text] = cells.slice(i, i + 5);
        const span = document.createElement('span');
        const front = color(fg, 'var(--fg)'), back = color(bg, 'var(--bg)');
        // Runs are ASCII or one grapheme, with explicit continuation cells.
        const visible = style & 65536 ? ' '.repeat(width) : text;
        span.textContent = visible;
        if (/^[\x20-\x7e]*$/.test(visible)) line.push(...visible);
        else {
            line.push(visible);
            for (let j = 1; j < width; j++) line.push('');
        }
        span.style.width = `calc(var(--w) * ${width})`;
        span.style.color = style & 65536 ? 'transparent' : style & 8 ? back : front;
        span.style.backgroundColor = style & 8 ? front : back;
        if (style & 1) span.style.fontWeight = 'bold';
        if (style & 2) span.style.opacity = '0.67';
        if (style & 256) span.style.fontStyle = 'italic';
        if (style & 4) span.style.textDecoration = style & 262144 ? 'underline double' : 'underline';
        if (style & 131072) span.style.textDecoration = 'line-through';
        fragment.append(span);
    }
    display.children[index].replaceChildren(fragment);
}

function draw([rows, cols, y, x, tracking, layout, ...changes]) {
    const [policy, ...areas] = layout.split(';');
    copyEnabled = policy !== '0';
    lines.length = rows;
    panes = areas.map(area => area.split(',').map(Number));
    const active = panes.find(area => area[4]);
    border.hidden = !active || panes.length < 2;
    if (!border.hidden) {
        const [left, top, width, height] = active;
        border.style.left = `calc(var(--w) * ${left})`;
        border.style.top = `calc(var(--h) * ${top})`;
        border.style.width = `calc(var(--w) * ${width})`;
        border.style.height = `calc(var(--h) * ${height})`;
    }
    mouse = !!tracking;
    while (display.childElementCount > rows) display.lastChild.remove();
    while (display.childElementCount < rows) display.append(document.createElement('div'));
    for (const row of changes) drawRow(row);
    cursor.hidden = y < 0;
    if (y >= 0) {
        keys.style.left = cursor.style.left = `calc(var(--w) * ${x})`;
        keys.style.top = cursor.style.top = `calc(var(--h) * ${y})`;
    }
    if (statusLine.textContent === 'Connecting…') statusLine.hidden = true;
}

function fit() {
    const box = measure.getBoundingClientRect();
    cellWidth = box.width / measure.textContent.length;
    cellHeight = box.height;
    document.body.style.setProperty('--w', `${cellWidth}px`);
    const cols = Math.max(1, Math.floor(display.clientWidth / cellWidth));
    const rows = Math.max(1, Math.floor(display.clientHeight / cellHeight));
    // Distribute the spare pixels so the status row meets the bottom edge.
    cellHeight = display.clientHeight / rows;
    document.body.style.setProperty('--h', `${cellHeight}px`);
    const size = `${rows} ${cols}`;
    if (view && dimensions !== size) {
        drag = null;
        send('/size', size);
    }
    dimensions = size;
    return size;
}

function finish(message) {
    closed = true;
    cursor.hidden = true;
    keys.disabled = true;
    statusLine.textContent = message;
    statusLine.hidden = false;
}

async function post(path, body) {
    const headers = {Authorization: 'Bearer ' + token};
    if (view) headers['X-View'] = view;
    const response = await fetch(path, {method: 'POST', headers, body,
        credentials: 'omit', redirect: 'error', cache: 'no-store'});
    if (!response.ok) throw new Error('Terminal request declined');
    return response;
}

// Keep edits ordered even when a paste spans several PTY writes. Never retry input.
let pending = Promise.resolve();
function send(path, body) {
    if (!closed) statusLine.hidden = true;
    pending = pending.then(async () => {
        if (!closed && view) await post(path, body);
    }).catch(() => finish('Input interrupted. Reload to reconnect.'));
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
    if (!view || closed || e.defaultPrevented) return;
    drag = null;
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
    if (!view || closed || !e.clipboardData) return;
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
    return [Math.max(0, Math.floor(e.clientX / cellWidth)),
        Math.max(0, Math.floor(e.clientY / cellHeight))];
}
function pointer(e, button, release = false) {
    const [x, y] = position(e);
    write(`\x1b[<${button};${x + 1};${y + 1}${release ? 'm' : 'M'}`);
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
        const line = drag.lines[top + at] || [];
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
        await navigator.clipboard.writeText(text);
    } catch {
        statusLine.textContent = 'Clipboard blocked. Allow clipboard access or Shift-drag to copy.';
        statusLine.hidden = false;
    }
}
display.addEventListener('mousedown', e => {
    if (closed || e.button !== 0 || !mouse || e.shiftKey) return;
    e.preventDefault();
    // Clearing an already collapsed range drops the WebKit textarea caret.
    if (!getSelection().isCollapsed) getSelection().removeAllRanges();
    keys.focus({preventScroll:true});
    const [x, y] = position(e);
    const pane = panes.find(([l, t, w, h]) => x >= l && x < l + w && y >= t && y < t + h);
    drag = {pane, lines: lines.slice(), start: pane && (y - pane[1]) * pane[2] + x - pane[0]};
    pointer(e, 0);
});
window.addEventListener('mousemove', e => { if (drag && e.buttons === 1) pointer(e, 32); });
window.addEventListener('mouseup', e => {
    if (closed || e.button !== 0) return;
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
    if (mouse) pointer(e, e.deltaY < 0 ? 64 : 65);
    else send('/scroll', e.deltaY < 0 ? '3' : '-3');
}, {passive:false});
window.addEventListener('focus', () => keys.focus({preventScroll:true}));
window.addEventListener('blur', () => { drag = null; });

async function start() {
    if (!/^[0-9a-f]{32}$/.test(token)) return finish('Open the complete private terminal link.');
    const response = await post('/open', fit());
    view = response.headers.get('X-View');
    vim = response.headers.get('X-Vim') === '1';
    if (vim) document.title = 'snajpagent vm';
    new ResizeObserver(fit).observe(display);
    keys.focus({preventScroll:true});
    const reader = response.body.getReader(), decoder = new TextDecoder();
    let buffer = '';
    while (!closed) {
        const {value, done} = await reader.read();
        if (done) break;
        buffer += decoder.decode(value, {stream:true});
        let at;
        while ((at = buffer.indexOf('\n')) >= 0) {
            draw(JSON.parse(buffer.slice(0, at)));
            buffer = buffer.slice(at + 1);
        }
    }
    if (!closed) finish('Terminal disconnected. Reload if the server is still running.');
}
start().catch(() => finish('Cannot connect. Check the private link and reload.'));
