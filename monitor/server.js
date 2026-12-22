const express = require('express');
const path = require('path');
const fs = require('fs');
const net = require('net');
const { execFile } = require('child_process');
const db = require('./db');

const app = express();
app.use(express.json());

// ---- settings (environment variables, see README) ----
const PORT = Number(process.env.PORT) || 9000;
const SERVER_IP = process.env.SERVER_IP || '192.168.1.10';
const TINYPXE_PORT = Number(process.env.TINYPXE_PORT) || 8080;
const PARK_POLL_SECONDS = 5;
const STALE_MINUTES = 20;
const NEW_BADGE_MINUTES = 10;
const IMAGES_DIR = process.env.IMAGES_DIR || 'D:\\Images';

function normaliseMac(raw) {
  if (!raw) return null;
  const hex = raw.toString().trim().toLowerCase().replace(/[^0-9a-f]/g, '');
  if (!hex) return null;
  return hex.match(/.{1,2}/g).join(':');
}

function getClientIp(req) {
  let ip = req.socket.remoteAddress || '';
  if (ip.startsWith('::ffff:')) ip = ip.slice(7);
  return ip;
}

function nowSql() {
  return new Date().toISOString().slice(0, 19).replace('T', ' ');
}

function toUtcMs(ts) {
  return new Date(ts.replace(' ', 'T') + 'Z').getTime();
}

// ---- events (existing) ----
const insertEvent = db.prepare(`
  INSERT INTO events (mac, ip, stage, model, serial, message)
  VALUES (?, ?, ?, ?, ?, ?)
`);
const historyStmt = db.prepare(`
  SELECT id, mac, ip, stage, model, serial, message, ts
  FROM events
  WHERE mac = ?
  ORDER BY ts ASC
`);

// ---- machines ----
const getMachineStmt = db.prepare('SELECT * FROM machines WHERE mac = ?');
const insertMachineFromBootStmt = db.prepare(`
  INSERT INTO machines (mac, ip, first_seen, last_seen, last_poll, poll_count, assigned_image)
  VALUES (?, ?, ?, ?, ?, 1, NULL)
`);
const touchPollStmt = db.prepare(`
  UPDATE machines SET ip = ?, last_seen = ?, last_poll = ?, poll_count = poll_count + 1 WHERE mac = ?
`);
const insertMachineMinimalStmt = db.prepare(`
  INSERT INTO machines (mac, first_seen, last_seen, assigned_image, poll_count)
  VALUES (?, ?, ?, NULL, 0)
`);
const updateMachineStatusStmt = db.prepare(`
  UPDATE machines SET ip = ?, model = ?, serial = ?, last_seen = ? WHERE mac = ?
`);
const clearAssignedImageStmt = db.prepare(`UPDATE machines SET assigned_image = NULL WHERE mac = ?`);
const setAssignedImageStmt = db.prepare(`UPDATE machines SET assigned_image = ? WHERE mac = ?`);
const setLabelStmt = db.prepare(`UPDATE machines SET label = ?, notes = ? WHERE mac = ?`);
const countLabelStmt = db.prepare(`SELECT COUNT(*) AS c FROM machines WHERE label = ? AND mac != ?`);
const deleteMachineStmt = db.prepare(`DELETE FROM machines WHERE mac = ?`);

const listMachinesStmt = db.prepare(`
  SELECT
    m.mac, m.label, m.notes,
    m.ip AS m_ip, m.model AS m_model, m.serial AS m_serial,
    m.assigned_image, m.first_seen, m.last_seen AS m_last_seen,
    m.last_poll, m.poll_count,
    e.stage AS stage, e.ts AS event_ts,
    e.ip AS e_ip, e.model AS e_model, e.serial AS e_serial
  FROM machines m
  LEFT JOIN (
    SELECT e1.* FROM events e1
    INNER JOIN (SELECT mac, MAX(id) AS maxid FROM events GROUP BY mac) e2
      ON e1.mac = e2.mac AND e1.id = e2.maxid
  ) e ON e.mac = m.mac
  ORDER BY m.first_seen DESC
`);

// ---- images (source of truth = files actually on disk in IMAGES_DIR) ----
const imageMetaStmt = db.prepare('SELECT display_name, wim_index FROM images WHERE filename = ?');

function listImagesFromDisk() {
  try {
    return fs.readdirSync(IMAGES_DIR).filter((f) => f.toLowerCase().endsWith('.wim'));
  } catch (err) {
    console.error(`[${new Date().toISOString()}] cannot read IMAGES_DIR ${IMAGES_DIR}:`, err.message);
    return [];
  }
}

function listImages() {
  return listImagesFromDisk()
    .sort()
    .map((filename) => {
      const meta = imageMetaStmt.get(filename);
      return {
        filename,
        display_name: meta && meta.display_name ? meta.display_name : filename,
        wim_index: meta && meta.wim_index ? meta.wim_index : 1
      };
    });
}

function isValidImage(filename) {
  return listImagesFromDisk().includes(filename);
}

function ensureMachine(mac) {
  const existing = getMachineStmt.get(mac);
  if (!existing) {
    const now = nowSql();
    insertMachineMinimalStmt.run(mac, now, now);
  }
}

function deriveStatus(row) {
  if (row.stage === 'done') return 'done';
  if (row.stage && row.stage.startsWith('failed-')) return 'failed';
  if (!row.assigned_image) return 'parked';
  const ts = row.event_ts || row.m_last_seen;
  if (ts) {
    const ageMs = Date.now() - toUtcMs(ts);
    if (ageMs > STALE_MINUTES * 60 * 1000) return 'stale';
  }
  return 'running';
}

// ---- /boot : iPXE park-or-deploy script ----
app.get('/boot', (req, res) => {
  const mac = normaliseMac(req.query.mac);
  const ip = getClientIp(req);
  res.type('text/plain');

  if (!mac) {
    res.status(400).send('missing mac');
    return;
  }

  const now = nowSql();
  const existing = getMachineStmt.get(mac);
  if (!existing) {
    insertMachineFromBootStmt.run(mac, ip, now, now, now);
  } else {
    touchPollStmt.run(ip, now, now, mac);
  }
  const machine = getMachineStmt.get(mac);

  if (machine.assigned_image) {
    const script = `#!ipxe
set boot-url http://${SERVER_IP}:${TINYPXE_PORT}
kernel \${boot-url}/wimboot
initrd \${boot-url}/wimboot-pe/BCD          BCD
initrd \${boot-url}/wimboot-pe/boot.sdi     boot.sdi
initrd \${boot-url}/wimboot-pe/boot.wim     boot.wim
boot
`;
    res.send(script);
  } else {
    const script = `#!ipxe
echo Registered. Waiting for assignment...
sleep ${PARK_POLL_SECONDS}
chain http://${SERVER_IP}:${PORT}/boot?mac=\${mac}
`;
    res.send(script);
  }
});

// ---- /image : bare text assigned image filename ----
app.get('/image', (req, res) => {
  const mac = normaliseMac(req.query.mac);
  res.type('text/plain');
  if (!mac) {
    res.send('');
    return;
  }
  const machine = getMachineStmt.get(mac);
  res.send(machine && machine.assigned_image ? machine.assigned_image : '');
});

// ---- /status : existing event log + machine upsert ----
app.get('/status', (req, res) => {
  const mac = normaliseMac(req.query.mac);
  const stage = req.query.stage || null;
  const model = req.query.model || null;
  const serial = req.query.serial || null;
  const message = req.query.message || null;
  const ip = getClientIp(req);

  console.log(`[${new Date().toISOString()}] /status mac=${mac} ip=${ip} stage=${stage} model=${model} serial=${serial} message=${message}`);

  try {
    insertEvent.run(mac, ip, stage, model, serial, message);
  } catch (err) {
    console.error(`[${new Date().toISOString()}] /status insert error:`, err.message);
  }

  if (mac) {
    const now = nowSql();
    const existing = getMachineStmt.get(mac);
    if (existing) {
      updateMachineStatusStmt.run(
        ip || existing.ip,
        model || existing.model,
        serial || existing.serial,
        now,
        mac
      );
    } else {
      insertMachineMinimalStmt.run(mac, now, now);
      updateMachineStatusStmt.run(ip, model, serial, now, mac);
    }
    if (stage === 'done') {
      clearAssignedImageStmt.run(mac);
    }
  }

  res.status(200).end();
});

// ---- assignment / labeling API ----
app.post('/api/assign', (req, res) => {
  const mac = normaliseMac(req.body.mac);
  if (!mac) return res.status(400).json({ error: 'mac required' });
  const image = req.body.image || null;
  if (image && !isValidImage(image)) {
    return res.status(400).json({ error: 'unknown image' });
  }
  ensureMachine(mac);
  setAssignedImageStmt.run(image, mac);
  res.json({ ok: true });
});

app.post('/api/assign-bulk', (req, res) => {
  const macs = Array.isArray(req.body.macs) ? req.body.macs : [];
  const image = req.body.image || null;
  if (image && !isValidImage(image)) {
    return res.status(400).json({ error: 'unknown image' });
  }
  let count = 0;
  for (const raw of macs) {
    const mac = normaliseMac(raw);
    if (!mac) continue;
    ensureMachine(mac);
    setAssignedImageStmt.run(image, mac);
    count++;
  }
  res.json({ ok: true, count });
});

app.post('/api/label', (req, res) => {
  const mac = normaliseMac(req.body.mac);
  if (!mac) return res.status(400).json({ error: 'mac required' });
  const label = (req.body.label ?? '').toString().trim() || null;
  const notes = (req.body.notes ?? '').toString().trim() || null;
  ensureMachine(mac);
  setLabelStmt.run(label, notes, mac);

  let duplicate = false;
  if (label) {
    duplicate = countLabelStmt.get(label, mac).c > 0;
  }
  res.json({ ok: true, duplicate });
});

app.delete('/api/machine/:mac', (req, res) => {
  const mac = normaliseMac(req.params.mac);
  if (!mac) return res.status(400).json({ error: 'mac required' });
  deleteMachineStmt.run(mac);
  res.json({ ok: true });
});

app.get('/api/machines', (req, res) => {
  const rows = listMachinesStmt.all();
  const machines = rows.map((r) => {
    const status = deriveStatus(r);
    const lastPollAgeSec = r.last_poll ? Math.floor((Date.now() - toUtcMs(r.last_poll)) / 1000) : null;
    return {
      mac: r.mac,
      label: r.label,
      notes: r.notes,
      ip: r.e_ip || r.m_ip,
      model: r.e_model || r.m_model,
      serial: r.e_serial || r.m_serial,
      assigned_image: r.assigned_image,
      stage: r.stage,
      status,
      first_seen: r.first_seen,
      last_seen: r.event_ts || r.m_last_seen,
      last_poll: r.last_poll,
      last_poll_age_sec: lastPollAgeSec,
      polling: status === 'parked' ? (lastPollAgeSec !== null && lastPollAgeSec <= 30) : null,
      poll_count: r.poll_count,
      is_new: Date.now() - toUtcMs(r.first_seen) < NEW_BADGE_MINUTES * 60 * 1000
    };
  });
  res.json(machines);
});

app.get('/api/machine/:mac', (req, res) => {
  const mac = normaliseMac(req.params.mac);
  const rows = historyStmt.all(mac);
  res.json(rows);
});

app.get('/api/images', (req, res) => {
  res.json(listImages());
});

// ---- TinyPXE: status and start ----
// This service runs without a desktop, so it cannot open TinyPXE itself. It starts the fixed
// scheduled task "TinyPXE", which opens it as administrator on the desktop of the logged-in user.
const TINYPXE_TASK = 'TinyPXE';

function run(file, args) {
  return new Promise((resolve) => {
    execFile(file, args, { windowsHide: true, timeout: 10000 }, (err, stdout, stderr) => {
      resolve({ ok: !err, out: String(stdout || ''), err: String(stderr || (err && err.message) || '').trim() });
    });
  });
}

function httpPortOpen() {
  return new Promise((resolve) => {
    const s = net.connect({ host: SERVER_IP, port: TINYPXE_PORT });
    const end = (v) => { s.destroy(); resolve(v); };
    s.setTimeout(1000, () => end(false));
    s.once('connect', () => end(true));
    s.once('error', () => end(false));
  });
}

async function readTinyPxe() {
  const list = await run('tasklist', ['/FI', 'IMAGENAME eq pxesrv.exe', '/FO', 'CSV', '/NH']);
  const running = /pxesrv\.exe/i.test(list.out);
  return { running, online: running && await httpPortOpen() };
}

let tinyPxeCache = { at: 0, value: null };
async function tinyPxeStatus() {
  if (!tinyPxeCache.value || Date.now() - tinyPxeCache.at > 3000) {
    tinyPxeCache = { at: Date.now(), value: readTinyPxe() };
  }
  return tinyPxeCache.value;
}

app.get('/api/tinypxe', async (req, res) => {
  res.json(await tinyPxeStatus());
});

app.post('/api/tinypxe/start', async (req, res) => {
  // Requiring JSON stops other websites from pressing this button through a visitor's browser.
  if (!req.is('application/json')) return res.status(415).json({ error: 'JSON required' });
  console.log(`[${new Date().toISOString()}] TinyPXE start requested by ${getClientIp(req)}`);
  let status = await readTinyPxe();
  if (!status.running) {
    const started = await run('schtasks', ['/run', '/tn', TINYPXE_TASK]);
    if (!started.ok) {
      console.error('TinyPXE task:', started.err);
      return res.status(500).json({ error: 'the TinyPXE task on the server did not start' });
    }
  }
  for (let i = 0; i < 10 && !status.online; i++) {
    await new Promise((r) => setTimeout(r, 1000));
    status = await readTinyPxe();
  }
  tinyPxeCache = { at: 0, value: null };
  if (!status.running) return res.status(500).json({ error: 'nobody is logged in on the server. Log in there' });
  res.json(status);
});

app.get('/', (req, res) => {
  res.sendFile(path.join(__dirname, 'public', 'index.html'));
});

app.listen(PORT, '0.0.0.0', () => {
  console.log(`PXE monitor listening on 0.0.0.0:${PORT}`);
});
