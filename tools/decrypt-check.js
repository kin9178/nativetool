#!/usr/bin/env node
/* 自检：把密文解回来，比对是否和明文逐字节相同 */
const fs = require('fs');
const crypto = require('crypto');
const KEY_HEX = '9f3c1d7a5b2e8640c1a9d4f6b8e2031757ac6e8d2f4091b3c7d5a6e8f1029384';
const [, , enc, plain] = process.argv;
const key = Buffer.from(KEY_HEX, 'hex');
const buf = fs.readFileSync(enc);
const iv = buf.subarray(0, 16);
const d = crypto.createDecipheriv('aes-256-cbc', key, iv);
const out = Buffer.concat([d.update(buf.subarray(16)), d.final()]);
const ok = plain ? out.equals(fs.readFileSync(plain)) : out[0] === 0x7f;
console.log(ok ? `OK ${out.length} B` : 'MISMATCH');
process.exit(ok ? 0 : 1);
