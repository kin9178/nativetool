/* 打单文件包：本体密文 + 版本 + 校验 + 公告 + 节点，全在一个文件里
 *
 * 用法:
 *   node tools/build-bundle.js <payload明文> <输出包> <本体版本> <引导器版本> <最低版本> [公告文件] [节点前缀]
 */
'use strict';
const fs = require('fs');
const crypto = require('crypto');

const KEY = Buffer.from('9f3c1d7a5b2e8640c1a9d4f6b8e2031757ac6e8d2f4091b3c7d5a6e8f1029384', 'hex');

const [, , inPath, outPath, pver, lver, minv, noticePath, mirror] = process.argv;
if (!inPath || !outPath) {
  console.error('用法: node build-bundle.js <payload> <out> <pver> <lver> <minv> [notice] [mirror]');
  process.exit(2);
}

const plain = fs.readFileSync(inPath);
const psha = crypto.createHash('sha256').update(plain).digest('hex');

const iv = crypto.randomBytes(16);
const c = crypto.createCipheriv('aes-256-cbc', KEY, iv);
const enc = Buffer.concat([iv, c.update(plain), c.final()]);

let notice = Buffer.alloc(0);
if (noticePath && noticePath !== '/dev/null' && fs.existsSync(noticePath)) {
  notice = fs.readFileSync(noticePath);
  while (notice.length && (notice[notice.length - 1] === 0x0a || notice[notice.length - 1] === 0x0d)) {
    notice = notice.slice(0, -1);
  }
}

const head = [
  'NTB1',
  'payload.version=' + (pver || '0.0.0'),
  'launcher.version=' + (lver || '0.0.0'),
  'min.version=' + (minv || pver || '0.0.0'),
  'payload.len=' + enc.length,
  'payload.sha256=' + psha,
  'notice.len=' + notice.length,
  'mirror=' + (mirror || ''),
  '',
  ''
].join('\n');

fs.writeFileSync(outPath, Buffer.concat([Buffer.from(head, 'utf8'), enc, notice]));
console.log(`  bundle ${outPath}  ${enc.length}B 密文 + ${notice.length}B 公告`);
