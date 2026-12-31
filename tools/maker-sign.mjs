#!/usr/bin/env node
// Refix Maker firmware imzalama aracı (bağımlılıksız). Şartname: docs/maker-loader-spec.md §4
//
//   node scripts/maker-sign.mjs keygen --out ~/.refix-maker-keys
//   node scripts/maker-sign.mjs sign --chip esp32c3 --version 0.1.0 --build 1 \
//        --bin build/firmware-esp32c3.bin --key ~/.refix-maker-keys/maker-signing-private.pem --out dist/
//   node scripts/maker-sign.mjs verify --manifest dist/manifest-esp32c3.json --bin build/firmware-esp32c3.bin \
//        --pub ~/.refix-maker-keys/maker-signing-public.pem
import { chmodSync, existsSync, mkdirSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { join, resolve } from "node:path";
import {
  HEADER_FILE,
  MAX_FIRMWARE_SIZE,
  PRIVATE_KEY_FILE,
  PUBLIC_KEY_FILE,
  UsageError,
  generateKeys,
  parseArgs,
  signManifest,
  verifyManifest,
} from "./maker-sign.lib.mjs";

const USAGE = `Kullanım:
  node scripts/maker-sign.mjs keygen --out <dizin>
  node scripts/maker-sign.mjs sign --chip <esp32c3|esp8266> --version <X.Y.Z> --build <n> --bin <imaj.bin> --key <özel.pem> --out <dizin|dosya.json>
  node scripts/maker-sign.mjs verify --manifest <manifest.json> --bin <imaj.bin> --pub <açık.pem>`;

const expand = (p) => resolve(p.startsWith("~/") ? join(homedir(), p.slice(2)) : p);

function readFile(path, what, max = MAX_FIRMWARE_SIZE) {
  const p = expand(path);
  if (!existsSync(p)) throw new UsageError(`${what} bulunamadı: ${p}`);
  const st = statSync(p);
  if (!st.isFile()) throw new UsageError(`${what} bir dosya değil: ${p}`);
  if (st.size > max) throw new UsageError(`${what} çok büyük: ${p}`);
  return readFileSync(p);
}

function keygen(args) {
  const { out } = parseArgs(args, ["out"]);
  const dir = expand(out);
  mkdirSync(dir, { recursive: true, mode: 0o700 });
  const priv = join(dir, PRIVATE_KEY_FILE);
  if (existsSync(priv)) throw new UsageError(`${priv} zaten var; üzerine yazılmaz (eski anahtarla imzalanmış cihazlar güncellenemez hale gelir).`);
  const k = generateKeys();
  writeFileSync(priv, k.privatePem, { mode: 0o600, flag: "wx" });
  chmodSync(priv, 0o600);
  writeFileSync(join(dir, PUBLIC_KEY_FILE), k.publicPem, { mode: 0o644 });
  writeFileSync(join(dir, HEADER_FILE), k.header, { mode: 0o644 });
  const insideRepo = dir.startsWith(process.cwd() + "/") || dir === process.cwd();
  console.log(`Anahtarlar üretildi: ${dir}
  ${PRIVATE_KEY_FILE}  ÖZEL (izin 0600) — yalnızca bu bilgisayarda kalsın, depoya/Vercel'e KOYMA
  ${PUBLIC_KEY_FILE}   açık anahtar (sign/verify için)
  ${HEADER_FILE}         refix-firmware/maker_loader/ içine kopyala (loader'a gömülür)

ÖNEMLİ:
  • Özel anahtarı şifreli bir yere (parola yöneticisi, şifreli USB) YEDEKLE. Kaybolursa sahadaki
    loader'lar yeni firmware kabul etmez; ancak loader yeniden yüklenerek kurtarılır.
  • .gitignore 'maker-signing*' ve '/maker-keys/' kalıplarını yok sayar; yine de anahtarı depo dışında tut.`);
  if (insideRepo) console.warn(`\nUYARI: ${dir} çalışma dizininin içinde. Depo dışına (ör. ~/.refix-maker-keys) taşıman önerilir.`);
}

function sign(args) {
  const o = parseArgs(args, ["chip", "version", "build", "bin", "key", "out"]);
  if (!/^\d+$/.test(o.build)) throw new UsageError("--build tamsayı olmalı");
  const bin = readFile(o.bin, "İmaj");
  const keyPem = readFile(o.key, "Özel anahtar", 16 * 1024).toString("utf8");
  if (!keyPem.includes("PRIVATE KEY")) throw new UsageError("--key bir PEM özel anahtar olmalı");
  const manifest = signManifest({ chip: o.chip, version: o.version, build: Number(o.build), bin, privateKeyPem: keyPem });
  let out = expand(o.out);
  if (!out.endsWith(".json")) {
    mkdirSync(out, { recursive: true });
    out = join(out, `manifest-${o.chip}.json`);
  }
  writeFileSync(out, JSON.stringify(manifest, null, 2) + "\n");
  console.log(`İmzalandı ve doğrulandı: ${out}
  chip=${manifest.chip} version=${manifest.version} build=${manifest.build} size=${manifest.size}
  sha256=${manifest.sha256}
Release varlıkları: manifest-${o.chip}.json + firmware-${o.chip}.bin (etiket: maker-v${o.version})`);
}

function verify(args) {
  const o = parseArgs(args, ["manifest", "bin", "pub"]);
  let manifest;
  try {
    manifest = JSON.parse(readFile(o.manifest, "Manifest", 64 * 1024).toString("utf8"));
  } catch (e) {
    if (e instanceof UsageError) throw e;
    throw new UsageError("Manifest geçerli JSON değil");
  }
  const bin = readFile(o.bin, "İmaj");
  const pub = readFile(o.pub, "Açık anahtar", 16 * 1024).toString("utf8");
  const r = verifyManifest(manifest, bin, pub);
  if (!r.ok) {
    console.error(`DOĞRULAMA BAŞARISIZ: ${r.reason}`);
    process.exit(2);
  }
  console.log("Doğrulandı: imza, boyut ve sha256 eşleşiyor.");
}

const [cmd, ...rest] = process.argv.slice(2);
try {
  if (cmd === "keygen") keygen(rest);
  else if (cmd === "sign") sign(rest);
  else if (cmd === "verify") verify(rest);
  else throw new UsageError(cmd ? `Bilinmeyen komut: ${cmd}` : "Komut eksik");
} catch (e) {
  if (e instanceof UsageError) {
    console.error(`Hata: ${e.message}\n\n${USAGE}`);
    process.exit(1);
  }
  console.error(`Hata: ${e instanceof Error ? e.message : String(e)}`);
  process.exit(1);
}
