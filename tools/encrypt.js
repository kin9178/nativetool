#!/usr/bin/env node
/* 把本体加密成 AES-256-CBC 密文：前 16 字节 IV，后面是密文。
 * 密钥必须和 src/updater.c 里的 NT_PAYLOAD_KEY 一致。
 * 用法: node tools/encrypt.js <明文> <密文>
 */
const fs = require('fs');
const crypto = require('crypto');

const KEY_HEX = '9f3c1d7a5b2e8640c1a9d4f6b8e2031757ac6e8d2f4091b3c7d5a6e8f1029384';

const [, , src, dst] = process.argv;
if (!src || !dst) {
  console.error('用法: node tools/encrypt.js <明文> <密文>');
  process.exit(2);
}

const key = Buffer.from(KEY_HEX, 'hex');
const iv = crypto.randomBytes(16);
const plain = fs.readFileSync(src);

const c = crypto.createCipheriv('aes-256-cbc', key, iv);
const out = Buffer.concat([iv, c.update(plain), c.final()]);
fs.writeFileSync(dst, out);
console.log(`  ${src} -> ${dst}  ${plain.length} B -> ${out.length} B`);
