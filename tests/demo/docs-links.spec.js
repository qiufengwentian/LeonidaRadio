'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { rawTest: test, expect } = require('./fixtures');

const ROOT = path.resolve(__dirname, '../..');
const SKIP = new Set(['.git', '.tmp', '.worktrees', 'node_modules', 'test-results', 'playwright-report']);

function markdownFiles(dir, out = []) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (SKIP.has(entry.name)) continue;
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) markdownFiles(full, out);
    else if (entry.name.toLowerCase().endsWith('.md')) out.push(full);
  }
  return out;
}

function stripFences(text) {
  return text.replace(/^```[^\n]*\n[\s\S]*?^```\s*$/gm, '');
}

// 近似 GitHub 的标题 slug：小写、去标点、空格变连字符，保留中文与字母数字。
function slug(heading) {
  return heading.trim().toLowerCase()
    .replace(/`/g, '')
    .replace(/[^\p{L}\p{N}\s_-]/gu, '')
    .trim()
    .replace(/\s+/g, '-');
}

function headingAnchors(markdown) {
  const anchors = new Set();
  for (const m of stripFences(markdown).matchAll(/^#{1,6}\s+(.+?)\s*#*\s*$/gm)) anchors.add(slug(m[1]));
  return anchors;
}

test('文档本地链接、图片与标题锚点均可解析', () => {
  const problems = [];
  const cache = new Map();
  const anchorsOf = file => {
    if (!cache.has(file)) cache.set(file, headingAnchors(fs.readFileSync(file, 'utf8')));
    return cache.get(file);
  };
  const files = markdownFiles(ROOT);
  for (const file of files) {
    const text = stripFences(fs.readFileSync(file, 'utf8'));
    const where = path.relative(ROOT, file).replaceAll('\\', '/');
    for (const m of text.matchAll(/\[[^\]]*\]\(([^)\s]+)(?:\s+"[^"]*")?\)/g)) {
      let target = m[1].trim();
      if (target.startsWith('<') && target.endsWith('>')) target = target.slice(1, -1);
      if (/^(https?:|mailto:|data:)/i.test(target)) continue;
      const hash = target.indexOf('#');
      const filePart = hash >= 0 ? target.slice(0, hash) : target;
      const anchor = hash >= 0 ? decodeURIComponent(target.slice(hash + 1)) : '';
      const resolved = filePart ? path.resolve(path.dirname(file), decodeURIComponent(filePart)) : file;
      if (!fs.existsSync(resolved)) { problems.push(`${where}: 目标不存在 ${target}`); continue; }
      if (anchor && resolved.toLowerCase().endsWith('.md')) {
        if (!anchorsOf(resolved).has(anchor.toLowerCase())) problems.push(`${where}: 锚点不存在 ${target}`);
      }
    }
  }
  expect(files.length).toBeGreaterThanOrEqual(10);
  expect(problems).toEqual([]);
});
