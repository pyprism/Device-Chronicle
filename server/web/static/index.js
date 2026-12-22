'use strict';

const POLL_MS = 2000;
const HISTORY = 45; // points kept for each card's sparkline
const cards = new Map(); // device id -> {root, parts..., history}
let latest = [];
let failures = 0;

const byId = id => document.getElementById(id);

function sparkline() {
    const ns = 'http://www.w3.org/2000/svg';
    const svg = document.createElementNS(ns, 'svg');
    svg.setAttribute('class', 'spark');
    svg.setAttribute('viewBox', '0 0 100 30');
    svg.setAttribute('preserveAspectRatio', 'none');
    svg.setAttribute('aria-hidden', 'true');
    const area = document.createElementNS(ns, 'path');
    const line = document.createElementNS(ns, 'polyline');
    svg.append(area, line);
    svg.update = values => {
        if (values.length < 2) { line.setAttribute('points', ''); area.setAttribute('d', ''); return; }
        const pts = values.map((v, i) => [100 * i / (values.length - 1), 29 - 28 * Math.min(100, Math.max(0, v)) / 100]);
        line.setAttribute('points', pts.map(p => p.join(',')).join(' '));
        area.setAttribute('d', 'M' + pts.map(p => p.join(',')).join(' L') + ' L100,30 L0,30 Z');
    };
    return svg;
}

function makeCard(id) {
    const root = el('article', 'card');
    const name = el('a');
    name.href = '/devices/' + encodeURIComponent(id);
    const title = el('div', 'card-name');
    title.append(name);
    const sub = el('div', 'card-sub');
    const status = el('span', 'chip status');
    const dot = el('span', 'dot');
    const stateText = el('span');
    status.append(dot, stateText);
    const head = el('div', 'card-head');
    const left = el('div');
    left.append(title, sub);
    head.append(left, status);

    const meters = {cpu: meter('CPU'), mem: meter('Memory'), disk: meter('Disk'), gpu: meter('GPU')};
    const grid = el('div', 'card-meters');
    grid.append(...Object.values(meters).map(m => m.root));
    const spark = sparkline();
    const foot = el('div', 'card-foot');

    const actions = el('div', 'card-actions');
    const rename = el('button', 'btn small', 'Rename');
    const remove = el('button', 'btn small danger', 'Remove');
    rename.type = remove.type = 'button';
    actions.append(rename, remove);
    root.append(head, grid, spark, foot, actions);

    const card = {id, root, name, sub, status, stateText, meters, spark, foot, history: [], device: null};
    rename.onclick = () => renameDevice(card);
    remove.onclick = () => removeDevice(card);
    return card;
}

function footItem(label, value) {
    const span = el('span');
    span.append(label + ' ', el('b', 'num', value));
    return span;
}

function updateCard(card, d, ordinal) {
    card.device = d;
    const online = d.online;
    const stale = online && d.latest && Date.now() - d.last_seen > Math.max(10000, 5 * (d.hello.interval_ms || 2000));
    const state = !online ? 'offline' : stale ? 'stale' : 'online';
    card.root.dataset.state = online ? 'online' : 'offline';
    card.status.dataset.state = state;
    card.stateText.textContent = state === 'stale' ? 'no data' : state;
    card.name.textContent = d.name;
    const hw = d.hello.hardware || {};
    card.sub.textContent = [`${d.hello.os} ${d.hello.arch}`, hw.cpu_model, online ? '' : 'last seen ' + ago(d.last_seen)]
        .filter(Boolean).join(' · ');

    const s = d.latest ? summarize(d.latest) : null;
    card.meters.cpu.set(s && s.cpu);
    card.meters.mem.set(s && s.mem, s && s.mem !== null ? `${s.mem.toFixed(0)}%` : undefined);
    card.meters.disk.set(s && s.disk && s.disk.percent);
    card.meters.disk.name.textContent = s && s.disk ? 'Disk ' + s.disk.mount : 'Disk';
    card.meters.gpu.root.hidden = !(s && s.gpu);
    card.meters.gpu.set(s && s.gpu && s.gpu.percent);

    if (s && s.cpu !== null) {
        if (card.history.length === 0 || ordinal !== card.lastOrdinal) card.history.push(s.cpu);
        if (card.history.length > HISTORY) card.history.shift();
    }
    card.lastOrdinal = ordinal;
    card.spark.update(card.history);

    const foot = [];
    if (s) {
        if (s.temp !== null) foot.push(footItem('Temp', show(s.temp, '°C')));
        if (s.rx !== null || s.tx !== null) foot.push(footItem('Net', `↓ ${rate(s.rx)} ↑ ${rate(s.tx)}`));
        if (s.uptime !== null) foot.push(footItem('Up', duration(s.uptime)));
    }
    card.foot.replaceChildren(...foot);
}

function sortValue(card, mode) {
    const s = card.device.latest ? summarize(card.device.latest) : {};
    if (mode === 'cpu') return s.cpu ?? -1;
    if (mode === 'memory') return s.mem ?? -1;
    return 0;
}

function render() {
    const query = byId('search').value.trim().toLowerCase();
    const mode = byId('sort').value;
    const grid = byId('devices');
    const seen = new Set();
    latest.forEach(d => {
        seen.add(d.id);
        if (!cards.has(d.id)) cards.set(d.id, makeCard(d.id));
        updateCard(cards.get(d.id), d, d.latest ? d.latest.ts : null);
    });
    for (const [id, card] of cards) {
        if (!seen.has(id)) { card.root.remove(); cards.delete(id); }
    }

    const visible = [...cards.values()].filter(c => {
        const d = c.device;
        return !query || [d.name, d.hello.os, d.hello.arch, d.id].some(t => String(t).toLowerCase().includes(query));
    });
    visible.sort((a, b) => {
        if (mode === 'status' && a.device.online !== b.device.online) return a.device.online ? -1 : 1;
        if (mode === 'cpu' || mode === 'memory') {
            const diff = sortValue(b, mode) - sortValue(a, mode);
            if (diff) return diff;
        }
        return a.device.name.localeCompare(b.device.name) || a.id.localeCompare(b.id);
    });
    // Touch the DOM only when the order changed, so a click or focus is not lost.
    const wanted = visible.map(c => c.root);
    const current = [...grid.children];
    if (wanted.length !== current.length || wanted.some((n, i) => n !== current[i])) grid.replaceChildren(...wanted);

    const online = latest.filter(d => d.online).length;
    byId('chips').replaceChildren(
        el('span', 'chip', `${latest.length} total`),
        el('span', 'chip', `${online} online`),
        el('span', 'chip', `${latest.length - online} offline`));
    byId('empty').hidden = latest.length > 0;
    if (latest.length > 0 && visible.length === 0) {
        byId('empty').hidden = false;
        byId('empty').replaceChildren(el('h2', '', 'No match'), el('p', '', 'No device matches the search.'));
    } else if (latest.length === 0) {
        byId('empty').replaceChildren(el('h2', '', 'No devices yet'),
            el('p', '', 'Install the Device Chronicle client on a machine and point it at this server.'));
    }
}

async function poll() {
    try {
        const res = await fetch('/api/v1/devices');
        if (!res.ok) throw new Error(res.status);
        latest = (await res.json()).devices || [];
        failures = 0;
        byId('error').hidden = true;
        render();
    } catch (e) {
        if (++failures >= 2) byId('error').hidden = false;
    }
    setTimeout(poll, POLL_MS);
}

async function renameDevice(card) {
    const name = await askDialog({
        title: 'Rename device', message: 'Leave empty to use the name the agent reports.',
        value: card.device.name, attrs: {maxLength: 64},
    });
    if (name === null) return;
    try {
        await api('PATCH', '/api/v1/devices/' + encodeURIComponent(card.id), {name: name.trim()});
        toast('Renamed.');
        poll.now();
    } catch (e) { toast('Rename failed: ' + e.message, 'error'); }
}

async function removeDevice(card) {
    const online = card.device.online;
    const ok = await askDialog({
        title: `Remove ${card.device.name}?`,
        message: online
            ? 'This device is online. Its history is deleted, but it will appear again at its next sample. Stop the agent to remove it for good.'
            : 'Its history and any custom name are deleted.',
        ok: 'Remove', danger: true,
    });
    if (ok === null) return;
    try {
        await api('DELETE', '/api/v1/devices/' + encodeURIComponent(card.id));
        toast('Removed.');
        poll.now();
    } catch (e) { toast('Remove failed: ' + e.message, 'error'); }
}

async function editRetention() {
    let current = 900;
    try { current = (await api('GET', '/api/v1/settings')).retention_seconds; } catch (e) { /* use default */ }
    const text = await askDialog({
        title: 'History length',
        message: 'How many minutes of samples the server keeps for each device (1 to 1440). Kept in memory, so a restart clears it.',
        value: String(Math.round(current / 60)), type: 'number', label: 'Minutes', attrs: {min: 1, max: 1440, step: 1},
    });
    if (text === null) return;
    const minutes = Number(text);
    if (!Number.isInteger(minutes) || minutes < 1 || minutes > 1440) { toast('Enter a whole number from 1 to 1440.', 'error'); return; }
    try {
        await api('PUT', '/api/v1/settings', {retention_seconds: minutes * 60});
        toast('Saved.');
        showRetention();
    } catch (e) { toast('Save failed: ' + e.message, 'error'); }
}

async function showRetention() {
    try {
        const s = await api('GET', '/api/v1/settings');
        const m = s.retention_seconds / 60;
        byId('retention').textContent = m >= 60 && m % 60 === 0 ? m / 60 + ' h' : Math.round(m) + ' min';
    } catch (e) { /* the banner already reports an unreachable server */ }
}

// Refresh right after an action instead of waiting for the next tick.
poll.now = fetchNow;
async function fetchNow() {
    try {
        const res = await fetch('/api/v1/devices');
        latest = (await res.json()).devices || [];
        render();
    } catch (e) { /* the regular poll reports errors */ }
}

byId('themeSlot').replaceWith(themeButton());
byId('settings').onclick = editRetention;
byId('search').oninput = render;
byId('sort').onchange = () => { try { localStorage.setItem('dc-sort', byId('sort').value); } catch (e) { /* ignore */ } render(); };
try { byId('sort').value = localStorage.getItem('dc-sort') || 'name'; } catch (e) { /* ignore */ }
setInterval(() => latest.length && render(), 10000); // keeps "last seen" and stale marks fresh
showRetention();
poll();
