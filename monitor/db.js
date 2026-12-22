const path = require('path');
const { DatabaseSync } = require('node:sqlite');

const db = new DatabaseSync(path.join(__dirname, 'pxe-monitor.db'));

db.exec(`
  CREATE TABLE IF NOT EXISTS events (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    mac TEXT,
    ip TEXT,
    stage TEXT,
    model TEXT,
    serial TEXT,
    message TEXT,
    ts DATETIME DEFAULT CURRENT_TIMESTAMP
  );
`);
db.exec(`CREATE INDEX IF NOT EXISTS idx_events_mac ON events (mac);`);
db.exec(`CREATE INDEX IF NOT EXISTS idx_events_ts ON events (ts);`);

db.exec(`
  CREATE TABLE IF NOT EXISTS machines (
    mac TEXT PRIMARY KEY,
    label TEXT DEFAULT NULL,
    notes TEXT DEFAULT NULL,
    ip TEXT,
    model TEXT,
    serial TEXT,
    assigned_image TEXT DEFAULT NULL,
    first_seen DATETIME,
    last_seen DATETIME,
    last_poll DATETIME,
    poll_count INTEGER DEFAULT 0
  );
`);

db.exec(`
  CREATE TABLE IF NOT EXISTS images (
    filename TEXT PRIMARY KEY,
    display_name TEXT,
    wim_index INTEGER DEFAULT 1
  );
`);

module.exports = db;
