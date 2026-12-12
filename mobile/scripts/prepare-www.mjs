import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, '..');
const REPO = path.resolve(ROOT, '..');
const WWW = path.join(ROOT, 'www');
const VENDOR = path.join(ROOT, 'vendor');

function fail(msg) { throw new Error(msg); }

function must(src, needle, replacement, label) {
  if (!src.includes(needle)) fail('Penanda tidak ditemukan: ' + label);
  return src.split(needle).join(replacement);
}

function mustRe(src, re, replacement, label) {
  if (!re.test(src)) fail('Pola tidak ditemukan: ' + label);
  return src.replace(re, replacement);
}

function copyDir(from, to) {
  if (!fs.existsSync(from)) fail('Folder tidak ada: ' + from);
  fs.mkdirSync(to, { recursive: true });
  for (const entry of fs.readdirSync(from, { withFileTypes: true })) {
    const s = path.join(from, entry.name);
    const d = path.join(to, entry.name);
    if (entry.isDirectory()) copyDir(s, d);
    else fs.copyFileSync(s, d);
  }
}

const HEAD_LINKS = '<link rel="stylesheet" href="css/tailwind.css" />';

function transform(html, name) {
  html = must(html, '<script src="https://cdn.tailwindcss.com"></script>', '', name + ': tailwind cdn');
  html = html.replace(/<script>\s*tailwind\.config[\s\S]*?<\/script>\s*/, '');
  html = must(html, '<script src="https://www.gstatic.com/firebasejs/10.14.1/firebase-app-compat.js"></script>', '<script src="vendor/firebase/firebase-app-compat.js"></script>', name + ': firebase-app');
  html = must(html, '<script src="https://www.gstatic.com/firebasejs/10.14.1/firebase-auth-compat.js"></script>', '<script src="vendor/firebase/firebase-auth-compat.js"></script>', name + ': firebase-auth');
  html = must(html, '<script src="https://www.gstatic.com/firebasejs/10.14.1/firebase-database-compat.js"></script>', '<script src="vendor/firebase/firebase-database-compat.js"></script>', name + ': firebase-db');
  html = must(html, 'content="width=device-width, initial-scale=1.0"', 'content="width=device-width, initial-scale=1.0, viewport-fit=cover"', name + ': viewport');

  if (name === 'index.html') {
    html = must(html, '<script src="https://cdn.jsdelivr.net/npm/chart.js"></script>', '<script src="vendor/chart.umd.js"></script>', name + ': chart.js');
    html = must(html, '<script src="https://unpkg.com/mqtt/dist/mqtt.min.js"></script>', '<script src="vendor/mqtt.min.js"></script>', name + ': mqtt');
    html = must(html, 'https://cdnjs.cloudflare.com/ajax/libs/font-awesome/6.5.1/css/all.min.css', 'vendor/fontawesome/css/all.min.css', name + ': fontawesome');
    html = must(html, '<link rel="preconnect" href="https://fonts.googleapis.com" />', '', name + ': preconnect gfonts');
    html = must(html, '<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin />', '', name + ': preconnect gstatic');
    html = mustRe(html, /<link href="https:\/\/fonts\.googleapis\.com\/css2[^"]*" rel="stylesheet" \/>/, '<link rel="stylesheet" href="vendor/fonts/fonts.css" />', name + ': google fonts');
    html = mustRe(html, /https:\/\/images\.unsplash\.com\/photo-[^"'\s)]+/g, 'assets/hero.jpg', name + ': hero image');
    html = must(html, '<nav class="no-print lg:hidden fixed bottom-0', '<nav id="bottom-nav" class="no-print lg:hidden fixed bottom-0', name + ': bottom nav id');
  }

  html = must(html, '<meta charset="UTF-8" />', '<meta charset="UTF-8" />\n  ' + HEAD_LINKS, name + ': head links');
  if (!html.includes('name="theme-color"')) {
    html = must(html, '</head>', '  <meta name="theme-color" content="#12352c" />\n</head>', name + ': theme color');
  }
  html = must(html, '</head>', '  <link rel="stylesheet" href="css/mobile.css" />\n</head>', name + ': mobile css');
  html = must(html, '</body>', '  <script src="vendor/capacitor/capacitor.js"></script>\n  <script src="vendor/capacitor/app.js"></script>\n  <script src="js/mobile.js"></script>\n</body>', name + ': mobile scripts');
  return html;
}

async function downloadHero() {
  const dest = path.join(ROOT, 'vendor', 'img', 'hero.jpg');
  if (fs.existsSync(dest) && fs.statSync(dest).size > 20000) return;
  const url = 'https://images.unsplash.com/photo-1592841200221-a6898f307baa?auto=format&fit=crop&w=1600&q=80';
  const res = await fetch(url);
  if (!res.ok) { console.warn('hero image gagal diunduh, dilewati'); return; }
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  fs.writeFileSync(dest, Buffer.from(await res.arrayBuffer()));
}

function buildTailwind() {
  const bin = path.join(ROOT, 'node_modules', 'tailwindcss', 'lib', 'cli.js');
  if (!fs.existsSync(bin)) fail('tailwindcss CLI tidak ada, jalankan npm install dulu');
  fs.mkdirSync(path.join(WWW, 'css'), { recursive: true });
  execFileSync(process.execPath, [
    bin,
    '-c', path.join(ROOT, 'tailwind.config.cjs'),
    '-i', path.join(ROOT, 'src', 'tailwind-input.css'),
    '-o', path.join(WWW, 'css', 'tailwind.css'),
    '--minify'
  ], { stdio: 'inherit', cwd: ROOT });
}

async function main() {
  fs.rmSync(WWW, { recursive: true, force: true });
  fs.mkdirSync(WWW, { recursive: true });

  for (const page of ['index.html', 'kebun.html']) {
    const raw = fs.readFileSync(path.join(REPO, page), 'utf8');
    fs.writeFileSync(path.join(WWW, page), transform(raw, page));
    console.log('transform', page);
  }

  copyDir(path.join(REPO, 'js'), path.join(WWW, 'js'));
  copyDir(VENDOR, path.join(WWW, 'vendor'));
  copyDir(path.join(REPO, 'assets', 'branding'), path.join(WWW, 'assets', 'branding'));
  await downloadHero();
  const heroSrc = path.join(ROOT, 'vendor', 'img', 'hero.jpg');
  fs.mkdirSync(path.join(WWW, 'assets'), { recursive: true });
  if (fs.existsSync(heroSrc)) fs.copyFileSync(heroSrc, path.join(WWW, 'assets', 'hero.jpg'));
  fs.mkdirSync(path.join(WWW, 'css'), { recursive: true });
  fs.copyFileSync(path.join(ROOT, 'src', 'mobile.css'), path.join(WWW, 'css', 'mobile.css'));
  fs.mkdirSync(path.join(WWW, 'js'), { recursive: true });
  fs.copyFileSync(path.join(ROOT, 'src', 'mobile.js'), path.join(WWW, 'js', 'mobile.js'));

  buildTailwind();
  console.log('www siap:', fs.readdirSync(WWW).join(', '));
}

main().catch(e => { console.error('PREPARE-WWW GAGAL:', e.message); process.exit(1); });
