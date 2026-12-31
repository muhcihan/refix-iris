// Geçici bir P-256 anahtarıyla şartname §4'e uygun test vektörü üretir (yalnızca test).
// Sunucu tarafındaki imzalama ile aynı: SHA-256 + ECDSA, dsaEncoding "ieee-p1363" (ham r||s).
// Kullanım: node gen_vector.mjs > vector.json
import { generateKeyPairSync, createSign, createHash, randomBytes } from "node:crypto";

const { privateKey, publicKey } = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
const jwk = publicKey.export({ format: "jwk" });
const pub = Buffer.concat([Buffer.from([4]), Buffer.from(jwk.x, "base64url"), Buffer.from(jwk.y, "base64url")]);

const bin = randomBytes(4096 + 17);
const sha256 = createHash("sha256").update(bin).digest("hex");
const chip = "esp32c3", version = "0.1.0", build = 7, size = bin.length;
const message = `refix-maker-fw|v1|${chip}|${version}|${build}|${size}|${sha256}`;
const s = createSign("SHA256");
s.update(message, "utf8");
const sig = s.sign({ key: privateKey, dsaEncoding: "ieee-p1363" }).toString("base64");

process.stdout.write(JSON.stringify({ pub: pub.toString("hex"), chip, version, build, size, sha256, message, sig, bin: bin.toString("hex") }) + "\n");
