// Refix Maker çevrimdışı imza araçları (bağımlılıksız, Node ≥ 18).
// Şartname: docs/maker-loader-spec.md §4. CLI: scripts/maker-sign.mjs
import { KeyObject, createHash, createPrivateKey, createPublicKey, generateKeyPairSync, sign as cryptoSign, verify as cryptoVerify } from "node:crypto";

export const CHIPS = ["esp32c3", "esp32s3", "esp32", "esp8266"];
export const SEMVER_RE = /^\d{1,4}\.\d{1,4}\.\d{1,4}$/;
export const MAX_FIRMWARE_SIZE = 16 * 1024 * 1024;
export const PRIVATE_KEY_FILE = "maker-signing-private.pem";
export const PUBLIC_KEY_FILE = "maker-signing-public.pem";
export const HEADER_FILE = "maker_pubkey.h";

export class UsageError extends Error {}

/** İmzalanan dize: refix-maker-fw|v1|<chip>|<version>|<build>|<size>|<sha256> */
export function signingString({ chip, version, build, size, sha256 }) {
  return `refix-maker-fw|v1|${chip}|${version}|${build}|${size}|${String(sha256).toLowerCase()}`;
}

export function checkFields({ chip, version, build }) {
  if (!CHIPS.includes(chip)) throw new UsageError(`--chip şunlardan biri olmalı: ${CHIPS.join(", ")}`);
  if (typeof version !== "string" || !SEMVER_RE.test(version)) throw new UsageError("--version X.Y.Z biçiminde olmalı (ör. 0.1.0)");
  if (!Number.isInteger(build) || build < 0 || build > 0x7fffffff) throw new UsageError("--build 0 ile 2147483647 arası tamsayı olmalı");
}

/** Açık anahtarın ham 65 baytı (04||X||Y) */
const asPublic = (k) => (k instanceof KeyObject && k.type === "public" ? k : createPublicKey(k));

export function rawPublicKey(publicKey) {
  const jwk = asPublic(publicKey).export({ format: "jwk" });
  if (jwk.crv !== "P-256") throw new UsageError("Anahtar P-256 (prime256v1) olmalı");
  return Buffer.concat([Buffer.from([4]), Buffer.from(jwk.x, "base64url"), Buffer.from(jwk.y, "base64url")]);
}

export function pubkeyHeader(raw) {
  const hex = [...raw].map((b) => `0x${b.toString(16).padStart(2, "0")}`);
  const rows = [];
  for (let i = 0; i < hex.length; i += 13) rows.push(`  ${hex.slice(i, i + 13).join(", ")}`);
  return `// Refix Maker firmware imza doğrulama açık anahtarı (ECDSA P-256, sıkıştırılmamış nokta 04||X||Y).
// scripts/maker-sign.mjs keygen ile üretildi. Bu dosya GİZLİ DEĞİLDİR; özel anahtar burada yoktur.
// Özel anahtar (${PRIVATE_KEY_FILE}) yalnızca imzalayan bilgisayarda kalmalı ve yedeklenmelidir.
#pragma once
#include <stdint.h>
constexpr uint8_t MAKER_PUBKEY[65] = {
${rows.join(",\n")}
};
`;
}

export function generateKeys() {
  const { privateKey, publicKey } = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
  const raw = rawPublicKey(publicKey);
  return {
    privatePem: privateKey.export({ type: "pkcs8", format: "pem" }),
    publicPem: publicKey.export({ type: "spki", format: "pem" }),
    raw,
    header: pubkeyHeader(raw),
  };
}

const loadPrivate = (pem) => {
  const key = createPrivateKey(pem);
  if (key.asymmetricKeyType !== "ec" || key.asymmetricKeyDetails?.namedCurve !== "prime256v1") throw new UsageError("Özel anahtar P-256 (prime256v1) olmalı");
  return key;
};

/** İmaj için imzalı manifest üretir ve hemen kendi imzasını doğrular. */
export function signManifest({ chip, version, build, bin, privateKeyPem }) {
  checkFields({ chip, version, build });
  if (!bin || bin.length < 1) throw new UsageError("İmaj dosyası boş");
  if (bin.length > MAX_FIRMWARE_SIZE) throw new UsageError("İmaj 16 MB'tan büyük");
  const key = loadPrivate(privateKeyPem);
  const size = bin.length;
  const sha256 = createHash("sha256").update(bin).digest("hex");
  const data = Buffer.from(signingString({ chip, version, build, size, sha256 }), "utf8");
  const sig = cryptoSign("sha256", data, { key, dsaEncoding: "ieee-p1363" });
  const manifest = { v: 1, chip, version, build, size, sha256, sig: sig.toString("base64") };
  const check = verifyManifest(manifest, bin, createPublicKey(key));
  if (!check.ok) throw new Error(`İmza kendi kendini doğrulamadı: ${check.reason}`);
  return manifest;
}

/** { ok: true } ya da { ok: false, reason } */
export function verifyManifest(manifest, bin, publicKey) {
  if (typeof manifest !== "object" || manifest === null) return { ok: false, reason: "manifest nesne değil" };
  const keys = Object.keys(manifest).sort().join(",");
  if (keys !== "build,chip,sha256,sig,size,v,version") return { ok: false, reason: "manifest alanları hatalı" };
  try {
    checkFields(manifest);
  } catch (e) {
    return { ok: false, reason: e.message };
  }
  if (manifest.v !== 1) return { ok: false, reason: "v 1 olmalı" };
  if (!Number.isInteger(manifest.size) || manifest.size < 1) return { ok: false, reason: "size hatalı" };
  if (typeof manifest.sha256 !== "string" || !/^[0-9a-f]{64}$/.test(manifest.sha256)) return { ok: false, reason: "sha256 hatalı" };
  const sig = typeof manifest.sig === "string" ? Buffer.from(manifest.sig, "base64") : Buffer.alloc(0);
  if (sig.length !== 64) return { ok: false, reason: "imza 64 bayt değil" };
  let pub;
  try {
    pub = asPublic(publicKey);
  } catch {
    return { ok: false, reason: "açık anahtar okunamadı" };
  }
  const data = Buffer.from(signingString(manifest), "utf8");
  if (!cryptoVerify("sha256", data, { key: pub, dsaEncoding: "ieee-p1363" }, sig)) return { ok: false, reason: "imza geçersiz" };
  if (bin) {
    if (bin.length !== manifest.size) return { ok: false, reason: `boyut uyuşmuyor (${bin.length} ≠ ${manifest.size})` };
    if (createHash("sha256").update(bin).digest("hex") !== manifest.sha256) return { ok: false, reason: "sha256 uyuşmuyor" };
  }
  return { ok: true };
}

/** "--a 1 --b x" → { a: "1", b: "x" }; bilinmeyen/eksik değer → UsageError */
export function parseArgs(argv, allowed) {
  const out = {};
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (!a.startsWith("--")) throw new UsageError(`Beklenmeyen argüman: ${a}`);
    const name = a.slice(2);
    if (!allowed.includes(name)) throw new UsageError(`Bilinmeyen seçenek: ${a} (geçerli: ${allowed.map((x) => `--${x}`).join(" ")})`);
    const v = argv[i + 1];
    if (v === undefined || v.startsWith("--")) throw new UsageError(`${a} için değer eksik`);
    if (name in out) throw new UsageError(`${a} iki kez verildi`);
    out[name] = v;
    i++;
  }
  for (const k of allowed) if (!(k in out)) throw new UsageError(`--${k} gerekli`);
  return out;
}
