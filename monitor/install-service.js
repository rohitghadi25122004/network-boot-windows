// Runs the monitor as a Windows service, so it starts with the server.
// Set SERVER_IP and IMAGES_DIR first, then run this as administrator.
const path = require('path');
const { Service } = require('node-windows');

if (!process.env.SERVER_IP) {
  console.error('Set SERVER_IP first, for example: set SERVER_IP=192.168.1.10');
  process.exit(1);
}
const env = ['SERVER_IP', 'IMAGES_DIR', 'PORT', 'TINYPXE_PORT']
  .filter((name) => process.env[name])
  .map((name) => ({ name, value: process.env[name] }));

const svc = new Service({
  name: 'PXE Monitor',
  description: 'PXE Deployment Monitor',
  script: path.join(__dirname, 'server.js'),
  env
});
svc.on('install', () => { svc.start(); console.log('Installed and started.'); });
svc.on('alreadyinstalled', () => console.log('Already installed.'));
svc.on('error', (e) => console.error(e));
svc.install();
