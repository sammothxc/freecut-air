// The bridge's single web page. Self-contained (no CDN) so it works on the
// setup access point with no internet.
#pragma once
#include <pgmspace.h>

static const char WEB_UI[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Freecut Air</title>
<style>
:root{--bg:#f6f7f9;--card:#fff;--ink:#1c2230;--muted:#667085;--line:#e2e5ea;--accent:#2a6fdb;--cut:#d0342c;--done:#1f9d55;--warn:#b7791f}
@media (prefers-color-scheme:dark){:root{--bg:#14171d;--card:#1c2028;--ink:#e8eaee;--muted:#98a1b0;--line:#2c323d;--accent:#5b93ec;--cut:#ef6a62;--done:#3fbf78;--warn:#e0a640}}
*{box-sizing:border-box}
body{margin:0;font:15px/1.45 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;background:var(--bg);color:var(--ink)}
header{display:flex;align-items:center;justify-content:space-between;padding:14px 20px;border-bottom:1px solid var(--line);background:var(--card)}
h1{font-size:17px;margin:0;letter-spacing:.2px}
.pill{font-size:13px;padding:3px 10px;border-radius:99px;background:var(--line);color:var(--ink)}
.pill.cutting,.pill.flashing{background:var(--accent);color:#fff}.pill.done{background:var(--done);color:#fff}.pill.paused,.pill.stopped{background:var(--warn);color:#fff}
main{display:grid;grid-template-columns:minmax(0,1fr) 320px;gap:20px;max-width:1100px;margin:0 auto;padding:20px}
@media (max-width:820px){main{grid-template-columns:1fr}}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:16px}
.card h2{font-size:13px;text-transform:uppercase;letter-spacing:.6px;color:var(--muted);margin:0 0 10px}
#drop{border:2px dashed var(--line);border-radius:10px;padding:18px;text-align:center;color:var(--muted);cursor:pointer;margin-bottom:16px}
#drop.over{border-color:var(--accent);color:var(--accent)}
canvas{width:100%;display:block;border-radius:6px}
dl{display:grid;grid-template-columns:auto 1fr;gap:4px 12px;margin:0}
dt{color:var(--muted)}dd{margin:0;font-variant-numeric:tabular-nums}
.row{display:flex;gap:10px;margin-top:14px}
button{flex:1;font:inherit;font-weight:600;padding:10px;border-radius:8px;border:1px solid var(--line);background:var(--card);color:var(--ink);cursor:pointer}
button.primary{background:var(--accent);border-color:var(--accent);color:#fff}
button:disabled{opacity:.45;cursor:default}
.bar{height:8px;background:var(--line);border-radius:99px;overflow:hidden;margin-top:14px}
.bar>div{height:100%;width:0;background:var(--accent);transition:width .4s}
.note{color:var(--muted);font-size:13px;margin:10px 0 0}
.note.bad{color:var(--cut)}
.err{color:var(--cut);font-size:13px;margin:10px 0 0;min-height:1em}
pre{margin:0;max-height:160px;overflow:auto;font:12px/1.4 ui-monospace,Menlo,Consolas,monospace;white-space:pre-wrap;color:var(--muted)}
input{width:100%;font:inherit;padding:8px;border-radius:6px;border:1px solid var(--line);background:var(--bg);color:var(--ink);margin:4px 0 10px}
details summary{cursor:pointer;color:var(--muted)}
aside{display:flex;flex-direction:column;gap:20px}
</style>
</head>
<body>
<header><h1>Freecut Air</h1><span id="pill" class="pill">connecting…</span></header>
<main>
  <section class="card">
    <div id="drop">Drop a <b>.fcj</b> file here, or click to choose one
      <input id="file" type="file" accept=".fcj" hidden></div>
    <canvas id="mat"></canvas>
    <p class="note">Mat as you load it: leading edge at the top, carriage home (blue dot) on the right.</p>
  </section>
  <aside>
    <div class="card">
      <h2>Job</h2>
      <dl id="info"><dt>No job loaded</dt><dd></dd></dl>
      <div class="bar"><div id="prog"></div></div>
      <p class="note" id="progtext"></p>
      <div class="row"><button id="cut" class="primary" disabled>Cut</button><button id="resume" class="primary" hidden>Resume</button><button id="stop" disabled>Stop</button></div>
      <p class="err" id="err"></p>
      <p class="note">Load the mat with <b>Load Paper</b> before cutting. The job sets speed and pressure; the keypad's +/- keys still adjust them while it cuts. Stop here finishes the current move, lifts the blade and stops; leave the mat loaded to <b>Resume</b>. Press <b>Stop</b> on the cutter to drop moves it has already received.</p>
    </div>
    <div class="card">
      <h2>Cutter says</h2>
      <pre id="log">(nothing yet: it prints its firmware name when powered on)</pre>
    </div>
    <div class="card">
      <h2>Cutter firmware</h2>
      <p class="note" style="margin:0 0 4px">Programs the cutter's ATmega over J5. The cutter stops while this runs and restarts afterwards.</p>
      <div class="row"><button id="ispcheck">Check connection</button><button id="ispbackup">Back up flash</button><button id="ispflash">Flash .hex…</button></div>
      <input id="hexfile" type="file" accept=".hex" hidden>
      <div class="bar"><div id="ispprog"></div></div>
      <p class="note" id="ispmsg"></p>
      <p class="note" id="ispdl" hidden><a href="/firmware/backup" download="cutter-backup.hex">Download cutter-backup.hex</a></p>
    </div>
    <div class="card">
      <h2>Bridge firmware</h2>
      <p class="note" id="bridgever" style="margin:0 0 4px"></p>
      <div class="row"><button id="otabtn">Update bridge (.bin)…</button></div>
      <input id="binfile" type="file" accept=".bin" hidden>
      <div class="bar"><div id="otaprog"></div></div>
      <p class="note" id="otamsg"></p>
    </div>
    <div class="card">
      <h2>WiFi</h2>
      <p class="note" id="wifi" style="margin:0 0 8px"></p>
      <details><summary>Change network</summary>
        <form id="wifiform" style="margin-top:10px">
          <label>Network name<input name="ssid" required></label>
          <label>Password<input name="pass" type="password"></label>
          <button class="primary" type="submit">Save and restart</button>
        </form>
      </details>
    </div>
  </aside>
</main>
<script>
const $ = id => document.getElementById(id);
const SPI = 400, MAX_Y = 4800;
let moves = [], bodyLen = 0, status = {}, otaBusy = false;

function parseBody(text) {
  // [{pen:'U'|'D', x, y, end: byte offset just past this command}]
  const out = []; let off = 0;
  for (const line of text.split('\n')) {
    off += line.length + 1;
    const m = /^P([UD])(\d+),(\d+);/.exec(line);
    if (m) out.push({pen: m[1], x: +m[2], y: +m[3], end: off});
  }
  return out;
}

function draw(sent) {
  const c = $('mat'), cs = getComputedStyle(document.documentElement);
  const css = {getPropertyValue: v => cs.getPropertyValue(v).trim()};
  const maxX = Math.max(0, ...moves.map(m => m.x));
  const matH = Math.max(12, maxX / SPI + 0.5), pad = 0.25;
  const w = c.clientWidth, s = w / (12 + 2 * pad);
  c.width = w * devicePixelRatio; c.height = (matH + 2 * pad) * s * devicePixelRatio;
  c.style.height = (matH + 2 * pad) * s + 'px';
  const g = c.getContext('2d');
  g.scale(devicePixelRatio, devicePixelRatio);
  const P = (x, y) => [((MAX_Y - y) / SPI + pad) * s, (x / SPI + pad) * s];
  g.fillStyle = css.getPropertyValue('--bg'); g.strokeStyle = css.getPropertyValue('--line');
  g.lineWidth = 1; g.fillRect(pad * s, pad * s, 12 * s, matH * s); g.strokeRect(pad * s, pad * s, 12 * s, matH * s);
  // 1 inch grid, measured from the mat's left and leading edges, with inch labels in the margin.
  g.save(); g.globalAlpha = 0.55; g.beginPath();
  for (let i = 1; i < 12; i++) { g.moveTo((pad + i) * s, pad * s); g.lineTo((pad + i) * s, (pad + matH) * s); }
  for (let i = 1; i < matH; i++) { g.moveTo(pad * s, (pad + i) * s); g.lineTo((pad + 12) * s, (pad + i) * s); }
  g.stroke(); g.restore();
  g.fillStyle = css.getPropertyValue('--muted'); g.font = Math.max(8, Math.min(11, pad * s * 0.8)) + 'px system-ui,sans-serif';
  g.textAlign = 'center'; g.textBaseline = 'middle';
  for (let i = 1; i < 12; i++) g.fillText(i, (pad + i) * s, pad * s / 2);
  for (let i = 1; i < matH; i++) g.fillText(i, pad * s / 2, (pad + i) * s);
  let px = 0, py = 0;
  for (const m of moves) {
    const [ax, ay] = P(px, py), [bx, by] = P(m.x, m.y);
    g.beginPath(); g.moveTo(ax, ay); g.lineTo(bx, by);
    if (m.pen === 'U') { g.setLineDash([4, 4]); g.strokeStyle = css.getPropertyValue('--line'); g.lineWidth = 1; }
    else { g.setLineDash([]); g.strokeStyle = css.getPropertyValue(m.end <= sent ? '--done' : '--cut'); g.lineWidth = 1.6; }
    g.stroke(); px = m.x; py = m.y;
  }
  g.setLineDash([]); g.fillStyle = css.getPropertyValue('--accent');
  const [hx, hy] = P(0, 0); g.beginPath(); g.arc(hx, hy, 4, 0, 7); g.fill();
}

function showInfo(j) {
  if (!j) { $('info').innerHTML = '<dt>No job loaded</dt><dd></dd>'; return; }
  const [x0, y0, x1, y1] = j.bounds, f = v => (v / SPI).toFixed(2);
  const rows = [['Name', j.name], ['Size', `${f(y1 - y0)} × ${f(x1 - x0)} in`],
    ['Position', `${f(MAX_Y - y1)} in from left, ${f(x0)} in from top`],
    ['Cut length', `${(j.cut_steps / SPI).toFixed(1)} in`], ['Speed', j.speed], ['Pressure', j.pressure]];
  $('info').innerHTML = rows.map(([k, v]) => `<dt>${k}</dt><dd>${String(v).replace(/[<&]/g, c => c === '<' ? '&lt;' : '&amp;')}</dd>`).join('');
}

async function loadJobBody() {
  const r = await fetch('/job');
  if (!r.ok) { moves = []; draw(0); return; }
  const text = await r.text();
  const body = text.slice(text.indexOf('\n') + 1);
  moves = parseBody(body); bodyLen = body.length; draw(status.sent || 0);
}

async function upload(file) {
  $('err').textContent = '';
  const fd = new FormData(); fd.append('job', file, file.name);
  const r = await fetch('/upload', {method: 'POST', body: fd});
  const j = await r.json().catch(() => ({error: 'upload failed'}));
  if (!r.ok) { $('err').textContent = j.error || 'upload failed'; return; }
  await poll(); await loadJobBody();
}

async function post(path) {
  $('err').textContent = '';
  const r = await fetch(path, {method: 'POST'});
  if (!r.ok) { const j = await r.json().catch(() => ({})); $('err').textContent = j.error || 'request failed'; }
  poll();
}

let lastState = '';
async function poll() {
  try { status = await (await fetch('/status')).json(); } catch { $('pill').textContent = 'offline'; $('pill').className = 'pill'; return; }
  const isp = status.isp || {}, flashing = isp.state === 'working';
  const st = flashing ? 'flashing' : status.paused ? 'paused' : status.state;
  const label = {flashing: 'flashing cutter', empty: 'no job', ready: 'ready', cutting: 'sending', paused: 'cutter busy', done: 'sent', stopped: 'stopped'}[st] || st;
  $('pill').textContent = label; $('pill').className = 'pill ' + st;
  showInfo(status.job);
  const pct = status.total ? Math.min(100, 100 * status.sent / status.total) : 0;
  $('prog').style.width = pct + '%';
  $('progtext').textContent = status.total ? `${pct.toFixed(0)}% sent to the cutter` : '';
  $('cut').disabled = flashing || !['ready', 'done', 'stopped'].includes(status.state);
  $('ispmsg').textContent = isp.message || '';
  $('ispmsg').className = 'note' + (isp.state === 'error' ? ' bad' : '');
  $('ispprog').style.width = isp.total ? (100 * isp.done / isp.total) + '%' : (isp.state === 'ok' ? '100%' : '0');
  $('ispdl').hidden = !isp.backup || flashing;
  $('ispcheck').disabled = $('ispbackup').disabled = $('ispflash').disabled = flashing || status.state === 'cutting';
  $('stop').disabled = status.state !== 'cutting';
  $('resume').hidden = !status.resume_at;
  $('resume').disabled = flashing;
  if (status.resume_at) $('cut').classList.remove('primary'); else $('cut').classList.add('primary');
  $('bridgever').textContent = (status.bridge_version || '') + '. Your WiFi settings and the loaded job are kept.';
  $('otabtn').disabled = otaBusy || flashing || status.state === 'cutting';
  if (otaBusy === 'restarting') { otaBusy = false; $('otamsg').textContent = 'Updated: now running ' + status.bridge_version; $('otaprog').style.width = '100%'; }
  $('log').textContent = status.cutter_log || '(nothing yet: it prints its firmware name when powered on)';
  const w = status.wifi || {};
  $('wifi').textContent = w.mode === 'setup' ? `Setup mode: connected via "${w.ssid}" at ${w.ip}. Enter your network below.`
    : `On "${w.ssid}" at ${w.ip} (signal ${w.rssi} dBm). Also at http://freecut.local`;
  if (moves.length && (status.state === 'cutting' || st !== lastState)) draw(status.sent);
  lastState = st;
}

$('drop').onclick = () => $('file').click();
$('file').onchange = e => e.target.files[0] && upload(e.target.files[0]);
$('drop').ondragover = e => { e.preventDefault(); $('drop').classList.add('over'); };
$('drop').ondragleave = () => $('drop').classList.remove('over');
$('drop').ondrop = e => { e.preventDefault(); $('drop').classList.remove('over'); e.dataTransfer.files[0] && upload(e.dataTransfer.files[0]); };
$('cut').onclick = () => (!status.resume_at || confirm('Start the job again from the beginning?')) && post('/cut');
$('resume').onclick = () => post('/cut?from=' + status.resume_at);
$('ispcheck').onclick = () => post('/firmware/check');
$('ispbackup').onclick = () => post('/firmware/backup');
$('ispflash').onclick = () => $('hexfile').click();
$('hexfile').onchange = async e => {
  const f = e.target.files[0]; e.target.value = '';
  if (!f) return;
  $('ispmsg').textContent = 'Uploading ' + f.name + '…';
  const fd = new FormData(); fd.append('hex', f, f.name);
  const r = await fetch('/firmware', {method: 'POST', body: fd});
  const j = await r.json().catch(() => ({error: 'upload failed'}));
  if (!r.ok) { $('ispmsg').textContent = j.error || 'upload failed'; $('ispmsg').className = 'note bad'; return; }
  const warn = status.isp && status.isp.backup ? '' : '\n\nNo backup of the current firmware has been taken: press Back up flash first to be able to undo this.';
  if (!confirm(`Flash ${f.name} (${(j.bytes / 1024).toFixed(1)} KB) to the cutter?\n\nThe cutter stops, its flash is erased and reprogrammed, then it restarts.` + warn)) { $('ispmsg').textContent = ''; return; }
  post('/firmware/flash');
};
$('stop').onclick = () => post('/stop');
$('otabtn').onclick = () => $('binfile').click();
$('binfile').onchange = e => {
  const f = e.target.files[0]; e.target.value = '';
  if (!f || !confirm(`Update the bridge with ${f.name} (${(f.size / 1024).toFixed(0)} KB)?\n\nIt restarts afterwards; this page reconnects by itself.`)) return;
  const fd = new FormData(); fd.append('bin', f, f.name);
  const x = new XMLHttpRequest();
  otaBusy = true; $('otamsg').className = 'note';
  x.upload.onprogress = p => { $('otaprog').style.width = (100 * p.loaded / p.total) + '%'; $('otamsg').textContent = `Uploading… ${(100 * p.loaded / p.total).toFixed(0)}%`; };
  x.onload = () => {
    const j = JSON.parse(x.responseText || '{}');
    if (x.status === 200) { otaBusy = 'restarting'; $('otamsg').textContent = 'Written and verified. Restarting…'; }
    else { otaBusy = false; $('otamsg').textContent = j.error || 'update failed'; $('otamsg').className = 'note bad'; $('otaprog').style.width = '0'; }
  };
  x.onerror = () => { otaBusy = false; $('otamsg').textContent = 'connection lost during upload'; $('otamsg').className = 'note bad'; };
  x.open('POST', '/update'); x.send(fd);
};
$('wifiform').onsubmit = async e => {
  e.preventDefault();
  const r = await fetch('/wifi', {method: 'POST', body: new URLSearchParams(new FormData(e.target))});
  $('err').textContent = r.ok ? 'Saved. Restarting; reconnect to your network and open http://freecut.local' : 'could not save';
};
window.onresize = () => draw(status.sent || 0);

poll().then(loadJobBody);
setInterval(poll, 1000);
</script>
</body>
</html>
)HTML";
