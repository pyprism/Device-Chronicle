'use strict';

// Everything an agent sends (names, sensors, notes) is shown with textContent only.
// Never build HTML from it.

const num = v => typeof v === 'number' && isFinite(v) ? v : null;
const show = (v, unit, digits = 0) => num(v) === null ? '–' : v.toFixed(digits) + unit;

function el(tag, className, text) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text !== undefined) node.textContent = text;
    return node;
}

function bytes(v) {
    if (num(v) === null) return '–';
    const units = ['B', 'KiB', 'MiB', 'GiB', 'TiB', 'PiB'];
    let i = 0;
    while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
    return v.toFixed(i && v < 100 ? 1 : 0) + ' ' + units[i];
}

const rate = v => num(v) === null ? '–' : bytes(v) + '/s';

function duration(s) {
    if (num(s) === null) return '–';
    const d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
    return d ? `${d}d ${h}h` : h ? `${h}h ${m}m` : `${m}m`;
}

function ago(ms) {
    const s = Math.max(0, Math.round((Date.now() - ms) / 1000));
    if (s < 5) return 'just now';
    if (s < 60) return s + 's ago';
    if (s < 3600) return Math.floor(s / 60) + 'm ago';
    if (s < 86400) return Math.floor(s / 3600) + 'h ago';
    return Math.floor(s / 86400) + 'd ago';
}

// ok / warn / crit for a 0-100 value; '' when there is no value.
function level(p) {
    if (num(p) === null) return '';
    return p >= 90 ? 'crit' : p >= 75 ? 'warn' : 'ok';
}
function tempLevel(c) {
    if (num(c) === null) return '';
    return c >= 85 ? 'crit' : c >= 75 ? 'warn' : 'ok';
}

const percent = (used, total) => num(used) !== null && num(total) ? 100 * used / total : null;

// The numbers a card or tile needs from one sample. Missing stays null.
function summarize(s) {
    const cpu = s.cpu || {}, mem = s.memory || {}, sys = s.system || {};
    let disk = null;
    for (const d of s.disks || []) {
        const p = percent(d.used_bytes, d.total_bytes);
        if (p !== null && (!disk || p > disk.percent)) disk = {percent: p, mount: d.mount, used: d.used_bytes, total: d.total_bytes};
    }
    let gpu = null;
    for (const g of s.gpus || []) {
        if (num(g.utilization_percent) !== null && (!gpu || g.utilization_percent > gpu.percent)) {
            gpu = {percent: g.utilization_percent, name: g.name};
        }
    }
    let temp = num(cpu.temp_c);
    if (temp === null) {
        for (const x of s.sensors || []) if (num(x.temp_c) !== null && (temp === null || x.temp_c > temp)) temp = x.temp_c;
    }
    let rx = null, tx = null;
    for (const n of s.network || []) {
        if (num(n.rx_bytes_per_s) !== null) rx = (rx || 0) + n.rx_bytes_per_s;
        if (num(n.tx_bytes_per_s) !== null) tx = (tx || 0) + n.tx_bytes_per_s;
    }
    return {
        cpu: num(cpu.usage_percent), freq: num(cpu.freq_mhz), load: cpu.load, temp,
        mem: percent(mem.used_bytes, mem.total_bytes), memUsed: mem.used_bytes, memTotal: mem.total_bytes,
        swap: percent(mem.swap_used_bytes, mem.swap_total_bytes), swapUsed: mem.swap_used_bytes, swapTotal: mem.swap_total_bytes,
        disk, gpu, rx, tx, uptime: num(sys.uptime_s), processes: num(sys.processes),
    };
}

// A labelled bar. set(null) shows a dash and an empty bar, never a zero.
function meter(label) {
    const root = el('div', 'meter');
    const head = el('div', 'meter-head');
    const name = el('span', 'meter-label', label);
    const value = el('span', 'meter-value', '–');
    head.append(name, value);
    const track = el('div', 'meter-track');
    const fill = el('div', 'meter-fill');
    track.append(fill);
    root.append(head, track);
    return {
        root, name,
        set(p, text) {
            const n = num(p);
            value.textContent = text !== undefined ? text : n === null ? '–' : n.toFixed(0) + '%';
            fill.style.width = n === null ? '0%' : Math.min(100, Math.max(0, n)) + '%';
            root.dataset.level = level(p);
        },
    };
}

/* theme: follows the system until the viewer picks one */
const theme = {
    listeners: [],
    current() {
        return document.documentElement.dataset.theme
            || (matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light');
    },
    set(name) {
        document.documentElement.dataset.theme = name;
        try { localStorage.setItem('dc-theme', name); } catch (e) { /* private mode */ }
        this.listeners.forEach(f => f());
    },
    onChange(f) { this.listeners.push(f); },
};
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => {
    if (!document.documentElement.dataset.theme) theme.listeners.forEach(f => f());
});

function themeButton() {
    const button = el('button', 'btn icon');
    button.type = 'button';
    const sync = () => {
        const dark = theme.current() === 'dark';
        button.textContent = dark ? '☀' : '☾';
        button.title = button.ariaLabel = dark ? 'Switch to light theme' : 'Switch to dark theme';
    };
    button.onclick = () => theme.set(theme.current() === 'dark' ? 'light' : 'dark');
    theme.onChange(sync);
    sync();
    return button;
}

function cssVar(name) {
    return getComputedStyle(document.documentElement).getPropertyValue(name).trim();
}
const seriesColors = () => [1, 2, 3, 4, 5, 6, 7, 8].map(i => cssVar('--s' + i));

/* toasts and dialogs */
function toast(message, kind) {
    let box = document.querySelector('.toasts');
    if (!box) { box = el('div', 'toasts'); document.body.append(box); }
    const t = el('div', 'toast' + (kind ? ' ' + kind : ''), message);
    t.setAttribute('role', kind === 'error' ? 'alert' : 'status');
    box.append(t);
    setTimeout(() => t.remove(), kind === 'error' ? 6000 : 3000);
}

// Resolves with the entered text, or null when cancelled.
function askDialog({title, message, value, label, type = 'text', ok = 'Save', danger = false, attrs = {}}) {
    return new Promise(resolve => {
        const dialog = el('dialog');
        const form = el('form');
        form.method = 'dialog';
        form.append(el('h2', '', title));
        if (message) form.append(el('p', '', message));
        let input = null;
        if (value !== undefined) {
            input = el('input');
            input.type = type;
            input.value = value;
            input.ariaLabel = label || title;
            Object.assign(input, attrs);
            form.append(input);
        }
        const actions = el('div', 'actions');
        const cancel = el('button', 'btn', 'Cancel');
        cancel.type = 'button';
        cancel.onclick = () => dialog.close('cancel');
        const confirm = el('button', 'btn ' + (danger ? 'danger' : 'primary'), ok);
        confirm.value = 'ok';
        actions.append(cancel, confirm);
        form.append(actions);
        dialog.append(form);
        dialog.onclose = () => {
            resolve(dialog.returnValue === 'ok' ? (input ? input.value : '') : null);
            dialog.remove();
        };
        document.body.append(dialog);
        dialog.showModal();
        if (input) { input.focus(); input.select(); }
    });
}

async function api(method, path, body) {
    const init = {method, headers: {}};
    if (body !== undefined) {
        init.headers['Content-Type'] = 'application/json';
        init.body = JSON.stringify(body);
    }
    const res = await fetch(path, init);
    if (!res.ok) {
        let reason = res.statusText || String(res.status);
        try { reason = (await res.json()).error || reason; } catch (e) { /* not JSON */ }
        throw new Error(reason);
    }
    return res.status === 204 ? null : res.json();
}
