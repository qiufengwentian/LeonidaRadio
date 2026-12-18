'use strict';
// 读取 TrueType/OpenType 的 cmap（format 4 与 12），得到字体实际覆盖的 Unicode 码点。
// Chrome 的 document.fonts.check 对子集外字符也可能返回 true，不能用来判断缺字。
const fs = require('node:fs');

function readCmap(file) {
  const buf = fs.readFileSync(file);
  const tables = {};
  const numTables = buf.readUInt16BE(4);
  for (let i = 0; i < numTables; i++) {
    const o = 12 + i * 16;
    tables[buf.toString('ascii', o, o + 4)] = { offset: buf.readUInt32BE(o + 8), length: buf.readUInt32BE(o + 12) };
  }
  if (!tables.cmap) throw new Error('字体缺少 cmap 表: ' + file);
  const base = tables.cmap.offset;
  const count = buf.readUInt16BE(base + 2);
  const codepoints = new Set();
  for (let i = 0; i < count; i++) {
    const record = base + 4 + i * 8;
    const sub = base + buf.readUInt32BE(record + 4);
    const format = buf.readUInt16BE(sub);
    if (format === 4) {
      const segX2 = buf.readUInt16BE(sub + 6);
      const seg = segX2 / 2;
      const endO = sub + 14;
      const startO = endO + segX2 + 2;
      const deltaO = startO + segX2;
      const rangeO = deltaO + segX2;
      for (let s = 0; s < seg; s++) {
        const end = buf.readUInt16BE(endO + s * 2);
        const start = buf.readUInt16BE(startO + s * 2);
        const delta = buf.readInt16BE(deltaO + s * 2);
        const range = buf.readUInt16BE(rangeO + s * 2);
        if (start === 0xffff) continue;
        for (let cp = start; cp <= end; cp++) {
          let gid;
          if (range === 0) gid = (cp + delta) & 0xffff;
          else {
            gid = buf.readUInt16BE(rangeO + s * 2 + range + (cp - start) * 2);
            if (gid !== 0) gid = (gid + delta) & 0xffff;
          }
          if (gid !== 0) codepoints.add(cp);
        }
      }
    } else if (format === 12) {
      const groups = buf.readUInt32BE(sub + 12);
      for (let g = 0; g < groups; g++) {
        const o = sub + 16 + g * 12;
        const start = buf.readUInt32BE(o);
        const end = buf.readUInt32BE(o + 4);
        const startGid = buf.readUInt32BE(o + 8);
        for (let cp = start; cp <= end; cp++) if (startGid + (cp - start) !== 0) codepoints.add(cp);
      }
    }
  }
  return codepoints;
}

module.exports = { readCmap };
