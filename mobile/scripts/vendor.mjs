import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, '..');
const VENDOR = path.join(ROOT, 'vendor');

const FILES = [
  ['https://www.gstatic.com/firebasejs/10.14.1/firebase-app-compat.js', 'firebase/firebase-app-compat.js'],
  ['https://www.gstatic.com/firebasejs/10.14.1/firebase-auth-compat.js', 'firebase/firebase-auth-compat.js'],
  ['https://www.gstatic.com/firebasejs/10.14.1/firebase-database-compat.js', 'firebase/firebase-database-compat.js'],
  ['https://cdn.jsdelivr.net/npm/chart.js@4.4.7/dist/chart.umd.js', 'chart.umd.js'],
  ['https://unpkg.com/mqtt@5.10.1/dist/mqtt.min.js', 'mqtt.min.js'],
  ['https://cdnjs.cloudflare.com/ajax/libs/font-awesome/6.5.1/css/all.min.css', 'fontawesome/css/all.min.css'],
  ['https://cdnjs.cloudflare.com/ajax/libs/font-awesome/6.5.1/webfonts/fa-solid-900.woff2', 'fontawesome/webfonts/fa-solid-900.woff2'],
  ['https://cdnjs.cloudflare.com/ajax/libs/font-awesome/6.5.1/webfonts/fa-regular-400.woff2', 'fontawesome/webfonts/fa-regular-400.woff2'],
  ['https://cdnjs.cloudflare.com/ajax/libs/font-awesome/6.5.1/webfonts/fa-brands-400.woff2', 'fontawesome/webfonts/fa-brands-400.woff2']
];

const FONT_CSS_URL = 'https://fonts.googleapis.com/css2?family=DM+Sans:wght@400;500;600;700&family=Plus+Jakarta+Sans:wght@600;700;800&family=JetBrains+Mono:wght@400;500;600;700&display=swap';
const UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36';

async function download(url, dest) {
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  const res = await fetch(url, { headers: { 'User-Agent': UA } });
  if (!res.ok) throw new Error(`${url} -> HTTP ${res.status}`);
  const buf = Buffer.from(await res.arrayBuffer());
  fs.writeFileSync(dest, buf);
  return buf.length;
}

async function vendorFonts() {
  const cssPath = path.join(VENDOR, 'fonts', 'fonts.css');
  const res = await fetch(FONT_CSS_URL, { headers: { 'User-Agent': UA } });
  if (!res.ok) throw new Error('fonts css -> HTTP ' + res.status);
  let css = await res.text();
  const urls = [...css.matchAll(/url\((https:\/\/fonts\.gstatic\.com\/[^)]+)\)/g)].map(m => m[1]);
  const uniq = [...new Set(urls)];
  const map = new Map();
  let i = 0;
  for (const u of uniq) {
    const name = `f${String(++i).padStart(2, '0')}.woff2`;
    await download(u, path.join(VENDOR, 'fonts', 'files', name));
    map.set(u, `files/${name}`);
  }
  for (const [u, local] of map) css = css.split(u).join(local);
  fs.mkdirSync(path.dirname(cssPath), { recursive: true });
  fs.writeFileSync(cssPath, css);
  return uniq.length;
}

function copyLocal(from, rel) {
  const dest = path.join(VENDOR, rel);
  if (!fs.existsSync(from)) throw new Error('File Capacitor tidak ada: ' + from);
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  fs.copyFileSync(from, dest);
  console.log('vendor', rel, fs.statSync(dest).size);
}

async function main() {
  copyLocal(path.join(ROOT, 'node_modules', '@capacitor', 'core', 'dist', 'capacitor.js'), 'capacitor/capacitor.js');
  copyLocal(path.join(ROOT, 'node_modules', '@capacitor', 'app', 'dist', 'plugin.js'), 'capacitor/app.js');
  let total = 0;
  for (const [url, rel] of FILES) {
    const dest = path.join(VENDOR, rel);
    if (fs.existsSync(dest) && fs.statSync(dest).size > 1000) { total += fs.statSync(dest).size; continue; }
    const n = await download(url, dest);
    total += n;
    console.log('vendor', rel, n);
  }
  if (!fs.existsSync(path.join(VENDOR, 'fonts', 'fonts.css'))) {
    const n = await vendorFonts();
    console.log('vendor fonts:', n, 'files');
  }
  console.log('vendor total watak:', total);
}

main().catch(e => { console.error('VENDOR GAGAL:', e.message); process.exit(1); });
