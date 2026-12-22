'use strict';

const deviceID = document.body.dataset.device;
const byId = id => document.getElementById(id);

let device = null;
let samples = [];
let retention = 900;
let rangeSeconds = Number(localStorage.getItem('dc-range') || 300);
let paused = false;
let pending = false;
let lastSampleAt = 0;
let removed = false;

/* ---------- charts ---------- */

const charts = new Map();      // element id -> echarts instance
const colorSlots = new Map();  // series key -> palette index; color follows the entity

function chart(id) {
    if (!charts.has(id)) {
        const c = echarts.init(byId(id));
        c.group = 'dc';
        charts.set(id, c);
        echarts.connect('dc');
    }
    return charts.get(id);
}

function resetCharts() {
    charts.forEach(c => c.dispose());
    charts.clear();
}

function colorFor(key) {
    if (!colorSlots.has(key)) colorSlots.set(key, colorSlots.size % 8);
    return seriesColors()[colorSlots.get(key)];
}

// series: [{name, get(sample), color?, dashed?, area?}]. Missing values stay gaps.
function draw(target, view, series, {format, max, min = 0}) {
    const text = cssVar('--text-2');
    const grid = cssVar('--grid');
    target.setOption({
        animation: false,
        textStyle: {color: text},
        color: series.map(s => s.color),
        tooltip: {
            trigger: 'axis', confine: true,
            backgroundColor: cssVar('--surface'), borderColor: cssVar('--border'),
            textStyle: {color: cssVar('--text')},
            valueFormatter: v => v === null || v === undefined ? '–' : format(Number(v)),
        },
        legend: {show: series.length > 1, type: 'scroll', top: 0, textStyle: {color: text}, data: series.map(s => s.name)},
        grid: {left: 8, right: 26, top: series.length > 1 ? 34 : 14, bottom: 4, containLabel: true},
        xAxis: {type: 'time', axisLine: {lineStyle: {color: grid}}, axisLabel: {color: text},
            splitLine: {show: false}, axisPointer: {lineStyle: {color: text}}},
        yAxis: {type: 'value', min, max, axisLabel: {color: text, formatter: v => format(v)},
            splitLine: {lineStyle: {color: grid}}, axisLine: {show: false}},
        series: series.map(s => ({
            name: s.name, type: 'line', showSymbol: false, sampling: 'lttb', connectNulls: false,
            lineStyle: {width: 2, type: s.dashed ? 'dashed' : 'solid'},
            areaStyle: s.area ? {opacity: .12} : undefined,
            emphasis: {focus: 'series'},
            data: view.map(x => [x.ts, num(s.get(x))]),
        })),
    }, {replaceMerge: ['series']});
}

const hasAny = (view, get) => view.some(x => num(get(x)) !== null);

/* ---------- tiles ---------- */

const tileDefs = [
    {key: 'cpu', label: 'CPU', lvl: s => level(s.cpu), value: s => show(s.cpu, '%'), bar: s => s.cpu,
        sub: s => s.freq === null ? '' : `${show(s.freq, ' MHz')}`, has: s => s.cpu !== null},
    {key: 'temp', label: 'Temperature', lvl: s => tempLevel(s.temp), value: s => show(s.temp, '°C'),
        sub: () => 'hottest sensor', has: s => s.temp !== null},
    {key: 'mem', label: 'Memory', lvl: s => level(s.mem), value: s => show(s.mem, '%'), bar: s => s.mem,
        sub: s => `${bytes(s.memUsed)} of ${bytes(s.memTotal)}`, has: s => s.mem !== null},
    {key: 'swap', label: 'Swap', lvl: s => level(s.swap), value: s => show(s.swap, '%'), bar: s => s.swap,
        sub: s => `${bytes(s.swapUsed)} of ${bytes(s.swapTotal)}`, has: s => s.swap !== null && s.swapTotal > 0},
    {key: 'gpu', label: 'GPU', lvl: s => level(s.gpu && s.gpu.percent), value: s => show(s.gpu && s.gpu.percent, '%'),
        bar: s => s.gpu && s.gpu.percent, sub: s => s.gpu ? s.gpu.name : '', has: s => !!s.gpu},
    {key: 'disk', label: 'Fullest disk', lvl: s => level(s.disk && s.disk.percent), value: s => show(s.disk && s.disk.percent, '%'),
        bar: s => s.disk && s.disk.percent, sub: s => s.disk ? s.disk.mount : '', has: s => !!s.disk},
    {key: 'rx', label: 'Network in', value: s => rate(s.rx), sub: () => '', has: s => s.rx !== null},
    {key: 'tx', label: 'Network out', value: s => rate(s.tx), sub: () => '', has: s => s.tx !== null},
    {key: 'load', label: 'Load average', value: s => s.load ? s.load.map(v => v.toFixed(2)).join('  ') : '–',
        sub: () => '1, 5, 15 min', has: s => Array.isArray(s.load) && s.load.length > 0},
    {key: 'uptime', label: 'Uptime', value: s => duration(s.uptime),
        sub: s => s.processes === null ? '' : `${s.processes} processes`, has: s => s.uptime !== null},
];
const tiles = new Map();

function tile(def) {
    const root = el('div', 'tile');
    root.dataset.key = def.key;
    const label = el('div', 'tile-label', def.label);
    const value = el('div', 'tile-value', '–');
    const sub = el('div', 'tile-sub');
    root.append(label, value, sub);
    let bar = null;
    if (def.bar) {
        bar = meter('');
        bar.root.querySelector('.meter-head').remove();
        root.append(bar.root);
    }
    byId('tiles').append(root);
    return {root, value, sub, bar};
}

function renderTiles(last) {
    const s = summarize(last);
    for (const def of tileDefs) {
        if (!tiles.has(def.key)) tiles.set(def.key, tile(def));
        const t = tiles.get(def.key);
        const present = def.has(s);
        t.root.hidden = !present;
        if (!present) continue;
        t.value.textContent = def.value(s);
        t.sub.textContent = def.sub(s);
        t.sub.title = t.sub.textContent;
        t.root.dataset.level = def.lvl ? def.lvl(s) : '';
        if (t.bar) t.bar.set(def.bar(s));
    }
}

/* ---------- sections ---------- */

function renderCores(last) {
    const cores = (last.cpu && last.cpu.cores_percent) || [];
    const box = byId('cores');
    byId('coresPanel').hidden = cores.length === 0;
    if (box.children.length !== cores.length) {
        box.replaceChildren(...cores.map((_, i) => {
            const c = el('div', 'core');
            const bar = el('div', 'core-bar');
            bar.append(el('div', 'core-fill'));
            c.append(bar, el('span', '', String(i)));
            return c;
        }));
    }
    cores.forEach((p, i) => {
        const c = box.children[i];
        const n = num(p);
        c.firstChild.firstChild.style.height = n === null ? '0%' : Math.min(100, Math.max(0, n)) + '%';
        c.dataset.level = level(n);
        c.title = `Core ${i}: ${show(n, '%')}`;
    });
}

const diskRows = new Map();
function renderDisks(last) {
    const disks = last.disks || [];
    byId('disksPanel').hidden = disks.length === 0;
    const keys = disks.map(d => d.mount + '\0' + d.name);
    if (keys.join('|') !== [...diskRows.keys()].join('|')) {
        diskRows.clear();
        byId('disks').replaceChildren(...disks.map((d, i) => {
            const m = meter('');
            diskRows.set(keys[i], m);
            return m.root;
        }));
    }
    disks.forEach((d, i) => {
        const m = diskRows.get(keys[i]);
        m.name.textContent = `${d.mount}  ·  ${d.name}`;
        const p = percent(d.used_bytes, d.total_bytes);
        m.set(p, p === null ? '–' : `${bytes(d.used_bytes)} / ${bytes(d.total_bytes)}  (${p.toFixed(0)}%)`);
    });
}

function topNames(view, list, get, limit) {
    const peak = new Map();
    for (const x of view) {
        for (const item of list(x) || []) {
            const v = num(get(item));
            if (v !== null) peak.set(item.name, Math.max(peak.get(item.name) ?? 0, v));
        }
    }
    return [...peak.entries()].sort((a, b) => b[1] - a[1]).slice(0, limit).map(e => e[0]).sort();
}

const lookup = (list, name) => (list || []).find(x => x.name === name) || {};

function renderNetwork(view) {
    const names = topNames(view, x => x.network, n => Math.max(num(n.rx_bytes_per_s) ?? 0, num(n.tx_bytes_per_s) ?? 0), 4);
    byId('networkPanel').hidden = names.length === 0;
    if (!names.length) return;
    const all = new Set(view.flatMap(x => (x.network || []).map(n => n.name)));
    byId('networkSub').textContent = all.size > names.length ? `Busiest ${names.length} of ${all.size} interfaces` : 'Solid in, dashed out';
    const series = names.flatMap(name => [
        {name: name + ' in', color: colorFor('net:' + name), get: x => lookup(x.network, name).rx_bytes_per_s, area: true},
        {name: name + ' out', color: colorFor('net:' + name), dashed: true, get: x => lookup(x.network, name).tx_bytes_per_s},
    ]);
    draw(chart('networkChart'), view, series, {format: rate});
}

function renderTemps(view) {
    const series = [];
    if (hasAny(view, x => x.cpu && x.cpu.temp_c)) {
        series.push({name: 'CPU', color: colorFor('temp:CPU'), get: x => x.cpu && x.cpu.temp_c});
    }
    const names = topNames(view, x => x.sensors, t => t.temp_c, 6);
    for (const name of names) series.push({name, color: colorFor('temp:' + name), get: x => lookup(x.sensors, name).temp_c});
    byId('tempPanel').hidden = series.length === 0;
    if (!series.length) return;
    const all = new Set(view.flatMap(x => (x.sensors || []).map(n => n.name)));
    byId('tempSub').textContent = all.size > names.length ? `Hottest ${names.length} of ${all.size} sensors` : '';
    draw(chart('tempChart'), view, series, {format: v => v.toFixed(0) + '°C'});
}

const gpuPanels = new Map();
function renderGPUs(view, last) {
    const gpus = last.gpus || [];
    const ids = gpus.map(g => g.id);
    if (ids.join('|') !== [...gpuPanels.keys()].join('|')) {
        for (const id of gpuPanels.keys()) { const c = charts.get('gpu:' + id); if (c) { c.dispose(); charts.delete('gpu:' + id); } }
        gpuPanels.clear();
        byId('gpus').replaceChildren(...gpus.map(g => {
            const panel = el('section', 'panel');
            const title = el('h2');
            const vendor = el('span', 'vendor', g.vendor || 'gpu');
            const label = el('span', '', ' ' + g.name);
            title.append(vendor, label);
            const sub = el('div', 'panel-sub');
            const stats = el('div', 'gpu-stats');
            const meters = el('div', 'gpu-meters');
            const usage = meter('Usage'), memory = meter('Memory');
            meters.append(usage.root, memory.root);
            const notes = el('div', 'panel-sub');
            const canvas = el('div', 'chart');
            panel.append(title, sub, meters, stats, canvas, notes);
            gpuPanels.set(g.id, {sub, stats, usage, memory, notes, canvas});
            return panel;
        }));
    }
    for (const g of gpus) {
        const p = gpuPanels.get(g.id);
        p.sub.textContent = g.driver ? 'Driver ' + g.driver : '';
        p.usage.set(g.utilization_percent);
        const memPct = percent(g.memory_used_bytes, g.memory_total_bytes);
        p.memory.name.textContent = g.memory_shared ? 'Memory (shared)' : 'Memory';
        p.memory.set(memPct, memPct === null ? (num(g.memory_used_bytes) === null ? '–' : bytes(g.memory_used_bytes))
            : `${bytes(g.memory_used_bytes)} / ${bytes(g.memory_total_bytes)}`);
        const stat = (label, value) => { const s = el('span'); s.append(label + ' ', el('b', 'num', value)); return s; };
        const items = [];
        if (num(g.power_w) !== null) items.push(stat('Power', show(g.power_w, ' W', 1)));
        if (num(g.freq_mhz) !== null) items.push(stat('Clock', show(g.freq_mhz, ' MHz')));
        if (num(g.fan_rpm) !== null) items.push(stat('Fan', show(g.fan_rpm, ' RPM')));
        else if (num(g.fan_percent) !== null) items.push(stat('Fan', show(g.fan_percent, '%')));
        for (const t of g.temperatures || []) if (num(t.temp_c) !== null) items.push(stat(t.name, show(t.temp_c, '°C')));
        p.stats.replaceChildren(...items);
        p.stats.hidden = items.length === 0;
        p.notes.textContent = (g.notes || []).join(' ');
        p.notes.hidden = !p.notes.textContent;

        const find = x => (x.gpus || []).find(y => y.id === g.id) || {};
        const series = [{name: 'Usage', color: colorFor('gpu:Usage'), area: true, get: x => find(x).utilization_percent}];
        for (const e of (g.engines || []).slice(0, 5)) {
            series.push({name: e.name, color: colorFor('gpu:' + e.name),
                get: x => (find(x).engines || []).find(y => y.name === e.name)?.utilization_percent});
        }
        series.push({name: 'Memory', color: colorFor('gpu:Memory'), dashed: true,
            get: x => percent(find(x).memory_used_bytes, find(x).memory_total_bytes)});
        const key = 'gpu:' + g.id;
        if (!charts.has(key)) {
            const c = echarts.init(p.canvas);
            c.group = 'dc';
            charts.set(key, c);
            echarts.connect('dc');
        }
        draw(charts.get(key), view, series, {format: v => v.toFixed(0) + '%', max: 100});
    }
}

// The two process tables share this: sorting, grouping by name and a bar under the busiest value.
const processTables = {
    io: {
        prefix: 'io', sort: 'rate', group: false, key: 'process_io',
        sums: ['read_bytes', 'write_bytes', 'read_bytes_per_s', 'write_bytes_per_s'],
        order: {
            rate: p => (num(p.read_bytes_per_s) ?? 0) + (num(p.write_bytes_per_s) ?? 0),
            total: p => (num(p.read_bytes) ?? 0) + (num(p.write_bytes) ?? 0),
        },
        columns: [
            {get: p => rate(p.read_bytes_per_s), bar: p => p.read_bytes_per_s, kind: 'read'},
            {get: p => rate(p.write_bytes_per_s), bar: p => p.write_bytes_per_s, kind: 'write'},
            {get: p => bytes(p.read_bytes)}, {get: p => bytes(p.write_bytes)},
        ],
        sub: (shown, sent, grouped) => `${grouped ? 'Programs' : 'Processes'} from the ${sent} busiest the agent sent. Totals count since each process started.`,
    },
    usage: {
        prefix: 'usage', sort: 'cpu', group: false, key: 'process_usage',
        sums: ['cpu_percent', 'memory_bytes'],
        order: {cpu: p => num(p.cpu_percent) ?? -1, memory: p => num(p.memory_bytes) ?? 0},
        columns: [
            {get: p => show(p.cpu_percent, '%', 1), bar: p => p.cpu_percent, kind: 'cpu'},
            {get: p => bytes(p.memory_bytes), bar: p => p.memory_bytes, kind: 'memory'},
            {get: (p, ctx) => ctx.ram ? show(100 * p.memory_bytes / ctx.ram, '%', 1) : '–'},
        ],
        sub: (shown, sent, grouped) => `${grouped ? 'Programs' : 'Processes'} from the ${sent} the agent sent: the busiest on the CPU and the largest in memory. 100% of CPU is one core.`,
    },
};

function renderProcessTable(t, last) {
    const data = last[t.key];
    const list = (data && data.processes) || [];
    byId(t.prefix + 'Panel').hidden = list.length === 0;
    if (!list.length) return;
    const rows = t.group ? groupByName(list, t.sums) : list.map(p => ({...p, count: 1}));
    const order = t.order[t.sort];
    rows.sort((a, b) => order(b) - order(a));
    const shown = rows.slice(0, 15);
    const ctx = {ram: num(last.memory && last.memory.total_bytes) || num(device && device.hello.hardware && device.hello.hardware.ram_bytes)};
    const peaks = t.columns.map(c => c.bar ? Math.max(1, ...shown.map(p => num(c.bar(p)) ?? 0)) : 0);
    byId(t.prefix + 'Rows').replaceChildren(...shown.map(p => {
        const tr = el('tr');
        const name = el('td', 'name', p.count > 1 ? `${p.name} ×${p.count}` : p.name);
        name.title = p.name;
        tr.append(name, el('td', 'r', p.count > 1 ? '' : String(p.pid)));
        t.columns.forEach((c, i) => {
            const td = el('td', 'r' + (c.bar ? ' busy' : ''), c.get(p, ctx));
            const v = c.bar && num(c.bar(p));
            if (v > 0) {
                const bar = el('span', 'bar ' + c.kind);
                bar.style.width = Math.max(2, 100 * v / peaks[i]) + '%';
                td.append(bar);
            }
            tr.append(td);
        });
        return tr;
    }));
    byId(t.prefix + 'Sub').textContent = t.sub(shown.length, list.length, t.group);
    const notes = byId(t.prefix + 'Notes');
    notes.textContent = ((data && data.notes) || []).join(' ');
    notes.hidden = !notes.textContent;
}

// Sums processes with the same program name, for programs that run many workers.
function groupByName(list, sums) {
    const groups = new Map();
    for (const p of list) {
        const g = groups.get(p.name) || {name: p.name, pid: p.pid, count: 0};
        g.count++;
        for (const key of sums) {
            if (num(p[key]) !== null) g[key] = (g[key] ?? 0) + p[key];
        }
        groups.set(p.name, g);
    }
    return [...groups.values()];
}

function renderUnavailable(last) {
    const list = last.unavailable || [];
    byId('unavailablePanel').hidden = list.length === 0;
    byId('unavailableTitle').textContent = `Unavailable metrics (${list.length})`;
    byId('unavailable').replaceChildren(...list.map(u => el('li', '', `${u.metric}: ${u.reason}`)));
}

/* ---------- render ---------- */

function visible() {
    const newest = samples.length ? samples[samples.length - 1].ts : 0;
    return rangeSeconds ? samples.filter(s => s.ts >= newest - rangeSeconds * 1000) : samples;
}

function render() {
    pending = false;
    if (paused) return;
    const last = samples[samples.length - 1];
    if (!last) return;
    const view = visible();

    renderTiles(last);
    const cpuNow = last.cpu && last.cpu.usage_percent;
    byId('cpuSub').textContent = last.cpu && last.cpu.cores_percent ? `${last.cpu.cores_percent.length} threads` : '';
    draw(chart('cpuChart'), view, [{name: 'CPU', color: colorFor('cpu'), area: true, get: x => x.cpu && x.cpu.usage_percent}],
        {format: v => v.toFixed(0) + '%', max: 100});
    byId('cpuPanel').hidden = num(cpuNow) === null && !hasAny(view, x => x.cpu && x.cpu.usage_percent);

    const total = last.memory && last.memory.total_bytes;
    byId('memorySub').textContent = total ? `${bytes(total)} installed` : '';
    const memSeries = [{name: 'Used', color: colorFor('mem'), area: true, get: x => x.memory && x.memory.used_bytes}];
    if (hasAny(view, x => x.memory && x.memory.swap_used_bytes) && last.memory.swap_total_bytes > 0) {
        memSeries.push({name: 'Swap used', color: colorFor('swap'), get: x => x.memory && x.memory.swap_used_bytes});
    }
    draw(chart('memoryChart'), view, memSeries, {format: bytes, max: total || undefined});
    byId('memoryPanel').hidden = !hasAny(view, x => x.memory && x.memory.used_bytes);

    renderCores(last);
    renderDisks(last);
    renderNetwork(view);
    renderTemps(view);
    renderProcessTable(processTables.usage, last);
    renderProcessTable(processTables.io, last);
    renderGPUs(view, last);
    renderUnavailable(last);
}

function scheduleRender() {
    if (!pending) {
        pending = true;
        requestAnimationFrame(render);
    }
}

/* ---------- header ---------- */

function setState(state, text) {
    byId('state').dataset.state = state;
    byId('stateText').textContent = text;
    byId('page').classList.toggle('offline-view', state !== 'online');
}

function updateState() {
    if (removed) return setState('removed', 'removed');
    if (!device) return;
    if (!device.online) return setState('offline', 'offline · last seen ' + ago(device.last_seen));
    const interval = (device.hello.interval_ms || 2000) * 5;
    if (lastSampleAt && Date.now() - lastSampleAt > Math.max(interval, 10000)) {
        return setState('stale', 'no data for ' + ago(lastSampleAt).replace(' ago', ''));
    }
    setState('online', lastSampleAt ? 'online · ' + ago(lastSampleAt) : 'online');
}

function setDevice(d) {
    device = d;
    byId('name').textContent = d.name;
    document.title = d.name + ' · Device Chronicle';
    const h = d.hello || {}, hw = h.hardware || {};
    const parts = [`${h.os} ${h.arch}`, hw.cpu_model, hw.cpu_cores ? hw.cpu_cores + ' cores' : '',
        hw.ram_bytes ? bytes(hw.ram_bytes) + ' RAM' : '', h.agent_version ? 'agent ' + h.agent_version : '',
        h.interval_ms ? 'every ' + h.interval_ms / 1000 + ' s' : ''].filter(Boolean);
    byId('meta').textContent = parts.join(' · ');
    updateState();
}

function trim() {
    const newest = samples.length ? samples[samples.length - 1].ts : 0;
    while (samples.length && (samples[0].ts < newest - retention * 1000 || samples.length > 10000)) samples.shift();
}

/* ---------- connection ---------- */

async function connect() {
    try { retention = (await api('GET', '/api/v1/settings')).retention_seconds || retention; } catch (e) { /* keep */ }
    const protocol = location.protocol === 'https:' ? 'wss' : 'ws';
    const ws = new WebSocket(`${protocol}://${location.host}/ws/dashboard/${encodeURIComponent(deviceID)}`);
    ws.onmessage = event => {
        const msg = JSON.parse(event.data);
        if (msg.type === 'snapshot') {
            samples = msg.samples || [];
            lastSampleAt = samples.length ? Date.now() : 0;
            setDevice(msg.device);
        } else if (msg.type === 'device') {
            setDevice(msg.device);
        } else if (msg.type === 'removed') {
            removed = true;
            samples = [];
            updateState();
            return;
        } else if (msg.type === 'sample') {
            samples.push(msg.sample);
            lastSampleAt = Date.now();
            trim();
        }
        updateState();
        scheduleRender();
    };
    ws.onclose = async () => {
        if (removed) return;
        if (!device) {
            // Never connected: a wrong address is not worth retrying.
            try {
                const {devices} = await api('GET', '/api/v1/devices');
                if (!devices.some(d => d.id === deviceID)) {
                    byId('name').textContent = 'Device not found';
                    byId('meta').textContent = 'It may have been removed. Devices appear again when their agent sends data.';
                    ['range', 'pause', 'export', 'rename'].forEach(id => { byId(id).hidden = true; });
                    return setState('removed', 'unknown device');
                }
            } catch (e) { /* the server is down; keep trying */ }
        }
        setState('reconnecting', 'reconnecting');
        setTimeout(connect, 3000);
    };
}

/* ---------- controls ---------- */

function syncRange() {
    document.querySelectorAll('#range button').forEach(b => {
        b.setAttribute('aria-pressed', String(Number(b.dataset.range) === rangeSeconds));
    });
}
byId('range').onclick = e => {
    const b = e.target.closest('button');
    if (!b) return;
    rangeSeconds = Number(b.dataset.range);
    try { localStorage.setItem('dc-range', String(rangeSeconds)); } catch (err) { /* ignore */ }
    syncRange();
    paused = false;
    syncPause();
    scheduleRender();
};

function syncPause() {
    byId('pause').setAttribute('aria-pressed', String(paused));
    byId('pause').textContent = paused ? 'Resume' : 'Pause';
}
byId('pause').onclick = () => { paused = !paused; syncPause(); if (!paused) scheduleRender(); };

byId('export').onclick = () => {
    const blob = new Blob([JSON.stringify({device, samples: visible()}, null, 1)], {type: 'application/json'});
    const a = el('a');
    a.href = URL.createObjectURL(blob);
    a.download = `${(device && device.name) || 'device'}-${new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-')}.json`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
};

byId('rename').onclick = async () => {
    const name = await askDialog({title: 'Rename device', message: 'Leave empty to use the name the agent reports.',
        value: device ? device.name : '', attrs: {maxLength: 64}});
    if (name === null) return;
    try {
        await api('PATCH', '/api/v1/devices/' + encodeURIComponent(deviceID), {name: name.trim()});
        toast('Renamed.');
    } catch (e) { toast('Rename failed: ' + e.message, 'error'); }
};

for (const t of Object.values(processTables)) {
    byId(t.prefix + 'Sort').onclick = e => {
        const b = e.target.closest('button');
        if (!b) return;
        t.sort = b.dataset.sort;
        byId(t.prefix + 'Sort').querySelectorAll('button').forEach(x => x.setAttribute('aria-pressed', String(x === b)));
        paused = false;
        syncPause();
        scheduleRender();
    };
    byId(t.prefix + 'Group').onclick = () => {
        t.group = !t.group;
        byId(t.prefix + 'Group').setAttribute('aria-pressed', String(t.group));
        paused = false;
        syncPause();
        scheduleRender();
    };
}

byId('themeSlot').replaceWith(themeButton());
// ECharts fixes its colors at creation, so a theme change builds the charts again.
theme.onChange(() => { resetCharts(); scheduleRender(); });
window.addEventListener('resize', () => charts.forEach(c => c.resize()));
syncRange();
setInterval(updateState, 1000);
connect();
