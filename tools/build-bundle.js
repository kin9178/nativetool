/* 打单文件包：本体 + 版本 + 校验 + 公告 + 节点，全在一个文件里（不加密）
 *
 * 用法:
 *   node tools/build-bundle.js <payload明文> <输出包> <本体版本> <引导器版本> <最低版本> [公告文件] [节点前缀]
 */
'use strict';
const fs = require('fs');
const crypto = require('crypto');

const [, , inPath, outPath, pver, lver, minv, noticePath, mirror] = process.argv;
if (!inPath || !outPath) {
  console.error('用法: node build-bundle.js <payload> <out> <pver> <lver> <minv> [notice] [mirror]');
  process.exit(2);
}

const plain = fs.readFileSync(inPath);
const psha = crypto.createHash('sha256').update(plain).digest('hex');

const body = plain;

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
  'payload.len=' + body.length,
  'payload.sha256=' + psha,
  'notice.len=' + notice.length,
  'mirror=' + (mirror || ''),
  '',
  ''
].join('\n');

fs.writeFileSync(outPath, Buffer.concat([Buffer.from(head, 'utf8'), body, notice]));
console.log(`  bundle ${outPath}  ${body.length}B 本体（明文）+ ${notice.length}B 公告`);
