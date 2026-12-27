const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const cp = require('node:child_process');

const root = path.resolve(__dirname, '..');
const node = process.execPath;
const python = resolvePython();
const localeNames = ['zh-CN', 'zh-TW', 'en'];
const read = relative => fs.readFileSync(path.join(root, relative));
const sha = relative => crypto.createHash('sha256').update(read(relative)).digest('hex');
const shaAbsolute = file => crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex');
const manifest = JSON.parse(read('packaging/manifest.json'));
const scratch = path.join(root, '.tmp', 'issue50-tests', `${process.pid}-${Date.now()}`);
const acceptanceRoot = path.join(root, '.tmp', 'issue-50-acceptance');
const localeVocabulary = [
  'title', 'subtitle', 'appearance', 'captions', 'tactical', 'resources', 'diagnostics',
  'appearanceDesc', 'captionsDesc', 'tacticalDesc', 'resourcesDesc', 'diagnosticsDesc',
  'language', 'subtitleLanguage', 'followSystem', 'simplifiedChinese', 'traditionalChinese',
  'english', 'resolution', 'spacing', 'compact', 'standard', 'live', 'sample', 'mica', 'micaHint',
  'lyrics', 'bottom', 'ped', 'auto', 'head', 'bottomPos', 'both', 'original', 'translation',
  'order', 'translationFirst', 'originalFirst', 'board', 'boardHint', 'lyricSettings',
  'lyricSettingsDesc', 'theme', 'sunset', 'tide', 'neon', 'mono', 'karaoke', 'karaokeHint',
  'showProgress', 'showProgressHint', 'showTime', 'showTimeHint', 'progressWidth',
  'progressWidthHint', 'progressPreview', 'pedBackground', 'none', 'soft', 'pedOpacity',
  'radio', 'music', 'npc', 'police', 'ready', 'disabled', 'enable', 'disable', 'check',
  'checked', 'resourceNote', 'runtime', 'eventCount', 'activeResources', 'target', 'runCheck',
  'clearLog', 'initialLog', 'passed', 'cleared', 'save', 'reset', 'saved', 'restored',
  'changed', 'loaded', 'storageError', 'close', 'shortcut',
];
const localeBytes = {
  'zh-CN': '5dcf8a55ddebc88a0000dd713cdec741cc47c9847c02fdc6d5a3da7a5d24e9c5',
  'zh-TW': 'fdde542d914f8363b1cc5d23fe77ea3ecef4fd592fd53c611c7a8755d0089006',
  en: 'f3bcd4881555bed1cf2ae03656ab692d37619b74dfed1620bf76075a410256ca',
};
const licenseBytes = {
  'fonts/LICENSE.txt': 'demos/hud/LICENSE.txt',
  'licenses/LeonidaRadio-GPL-3.0.txt': 'LICENSE',
  'licenses/miniz-MIT.txt': 'native/resources/third_party/miniz/LICENSE',
};
const minizLicenseHashLf = '6f20fa7672b00e2e975c291df737cf227addf3ad32e36fef3fe0f416e4664d3d';
const prebuiltRealAsi = process.env.LEONIDARADIO_PREBUILT_ASI
  ? path.resolve(root, process.env.LEONIDARADIO_PREBUILT_ASI)
  : null;

function run(command, args, options = {}) {
  const result = cp.spawnSync(command, args, {
    cwd: root, encoding: 'utf8', timeout: 60000, ...options,
  });
  assert.equal(result.error, undefined, `${command}: ${result.error}`);
  return result;
}

function runDeveloperCommand(args, options = {}) {
  const line = `"${cmake}" ${args.map(value => `"${value}"`).join(' ')}`;
  if (!process.env.LEONIDARADIO_PACKAGE_DEVELOPER_COMMAND) {
    return run(cmake, args, { timeout: 180000, ...options });
  }
  const command = `call "${process.env.LEONIDARADIO_PACKAGE_DEVELOPER_COMMAND}" >nul && ${line}`;
  return run('cmd.exe', ['/d', '/s', '/c', command], { timeout: 180000, ...options });
}

function commandVersion(executable) {
  const result = cp.spawnSync(executable, ['--version'], { encoding: 'utf8', timeout: 15000 });
  if (result.error || result.status !== 0) return null;
  return result.stdout;
}

function resolveCmake() {
  const configured = process.env.LEONIDARADIO_PACKAGE_CMAKE || process.env.CMAKE_COMMAND;
  const candidates = configured ? [configured] : ['cmake'];
  const pathValue = configured ? '' : (process.env.PATH || process.env.Path || '');
  const pathCandidates = pathValue.split(path.delimiter).filter(Boolean).map(directory => path.join(directory, 'cmake.exe'));
  for (const executable of [...candidates, ...pathCandidates]) {
    const version = commandVersion(executable);
    const parsed = version?.match(/version\s+(\d+)\.(\d+)(?:\.(\d+))?/i);
    if (parsed && (Number(parsed[1]) > 3 || (Number(parsed[1]) === 3 && Number(parsed[2]) >= 24))) {
      return executable;
    }
  }
  assert.fail('CMake 3.24 or newer was not found; set LEONIDARADIO_PACKAGE_CMAKE to its executable');
}

function resolvePython() {
  const configured = process.env.LEONIDARADIO_PACKAGE_PYTHON;
  const candidates = configured ? [configured] : ['python', 'python3', 'py'];
  for (const executable of candidates) {
    const result = cp.spawnSync(executable, ['-c', 'import sys; print(sys.executable)'], { encoding: 'utf8', timeout: 15000 });
    if (!result.error && result.status === 0 && result.stdout.trim()) return executable;
  }
  assert.fail('Python was not found; set LEONIDARADIO_PACKAGE_PYTHON to its executable');
}

function resolveAcceptanceInputs() {
  const sdk = process.env.LEONIDARADIO_PACKAGE_SDK || process.env.LEONIDARADIO_VICEHOOK_SDK;
  assert.ok(sdk, 'formal acceptance requires LEONIDARADIO_PACKAGE_SDK (or LEONIDARADIO_VICEHOOK_SDK)');
  const sdkRoot = path.resolve(sdk);
  assert.ok(fs.existsSync(path.join(sdkRoot, 'inc', 'main.h')), `SDK header missing under ${sdkRoot}`);
  assert.ok(fs.existsSync(path.join(sdkRoot, 'lib', 'ViceHook.lib')), `SDK import library missing under ${sdkRoot}`);
  const generator = process.env.LEONIDARADIO_PACKAGE_GENERATOR || '';
  const generatorPlatform = process.env.LEONIDARADIO_PACKAGE_GENERATOR_PLATFORM || '';
  const developerCommand = process.env.LEONIDARADIO_PACKAGE_DEVELOPER_COMMAND || '';
  if (developerCommand) assert.ok(fs.existsSync(developerCommand), `developer command environment was not found: ${developerCommand}`);
  if (generatorPlatform) assert.ok(generator, 'generator platform requires LEONIDARADIO_PACKAGE_GENERATOR');
  return { sdkRoot, generator, generatorPlatform, developerCommand };
}

const cmake = resolveCmake();

function cleanDirectory(target) {
  assert.ok(target.startsWith(`${root}${path.sep}.tmp${path.sep}`), target);
  fs.rmSync(target, { recursive: true, force: true });
  fs.mkdirSync(target, { recursive: true });
  return target;
}

function extract(archive, base, options = {}) {
  const target = cleanDirectory(path.join(base, 'extract', path.basename(archive, '.zip')));
  const relative = path.relative(root, target).replaceAll('\\', '/');
  const archiveFromTarget = path.relative(target, archive).replaceAll('\\', '/');
  const result = run(cmake, ['-E', 'tar', 'xf', archiveFromTarget], { cwd: target });
  assert.equal(result.status, 0, result.stderr || result.stdout);
  if (options.requireSingleRootFile !== false) {
    assert.equal(fs.readdirSync(target).filter(name => fs.statSync(path.join(target, name)).isFile()).length, 1);
  }
  return { target, relative };
}

function createFixtureArchive(archive, entries) {
  const script = `import json, sys, zipfile
path, entries = sys.argv[1], json.loads(sys.argv[2])
with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as output:
    for name, value in entries.items():
        info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_DEFLATED
        output.writestr(info, value.encode("utf-8"))
`;
  const result = run(python, ['-c', script, archive, JSON.stringify(entries)]);
  assert.equal(result.status, 0, result.stderr || result.stdout);
  assert.ok(fs.statSync(archive).size > 0, archive);
}

function expectedInstalledLayout(packageManifest) {
  const files = new Set([packageManifest.executable]);
  const directories = new Set([packageManifest.companion]);
  const addParents = installed => {
    let parent = path.posix.dirname(installed);
    while (parent !== '.' && parent !== '') {
      directories.add(parent);
      parent = path.posix.dirname(parent);
    }
  };
  for (const relative of Object.keys(packageManifest.files)) {
    const installed = path.posix.join(packageManifest.companion, relative);
    files.add(installed);
    addParents(installed);
  }
  for (const relative of packageManifest.directories) {
    const installed = path.posix.join(packageManifest.companion, relative);
    directories.add(installed);
    addParents(installed);
  }
  return { files: [...files].sort(), directories: [...directories].sort() };
}

function treePaths(directory) {
  const files = [];
  const directories = [];
  walk(directory, (relative, item) => {
    (item.isDirectory() ? directories : files).push(relative);
  });
  return { files: files.sort(), directories: directories.sort() };
}

function assertRejectedWithDiagnostics(result, independentPaths) {
  const diagnostic = `${result.stderr || ''}\n${result.stdout || ''}`.trim();
  assert.notEqual(result.status, 0, 'packaging must fail');
  assert.ok(diagnostic.length > 0, 'rejection must include a diagnostic');
  assert.match(diagnostic, /ASI|DLL|PE|binary|executable/i, 'diagnostic identifies the rejected artifact');
  assert.match(diagnostic, /fail|error|invalid|not |missing|no /i, 'diagnostic explains the rejection');
  for (const target of independentPaths) {
    if (!fs.existsSync(target)) continue;
    assert.ok(!fs.readdirSync(target, { recursive: true }).some(name => /\.zip$|\.partial$/i.test(String(name))),
      `no ZIP or partial output under ${target}`);
  }
}

test('archive inventory keeps full relative paths for same-named files at different levels and rejects misplaced entries', () => {
  const dir = cleanDirectory(path.join(scratch, 'archive-inventory'));
  const name = 'LeonidaRadio/locales/en.json';
  const sibling = 'LeonidaRadio/fonts/en.json';
  const nested = 'LeonidaRadio/locales/nested/en.json';
  const expectedFiles = {
    [name]: 'locales-at-top',
    [sibling]: 'fonts-at-top',
    [nested]: 'locales-one-level-deeper',
  };
  const expectedChecksums = Object.fromEntries(Object.entries(expectedFiles).map(([entry, value]) => [
    entry, crypto.createHash('sha256').update(value).digest('hex'),
  ]));
  const archive = path.join(dir, 'inventory.zip');
  createFixtureArchive(archive, expectedFiles);
  const { target } = extract(archive, path.join(dir, 'correct'), { requireSingleRootFile: false });
  assert.deepEqual(checksums(target), expectedChecksums);
  assert.equal(new Set(Object.values(checksums(target))).size, 3);
  const directories = [];
  walk(target, (relative, item) => { if (item.isDirectory()) directories.push(relative); });
  assert.deepEqual(directories.sort(), [
    'LeonidaRadio', 'LeonidaRadio/fonts', 'LeonidaRadio/locales', 'LeonidaRadio/locales/nested',
  ]);

  const changed = path.join(dir, 'changed');
  fs.mkdirSync(changed, { recursive: true });
  fs.cpSync(target, changed, { recursive: true });
  fs.writeFileSync(path.join(changed, 'LeonidaRadio', 'locales', 'en.json'), expectedFiles[sibling]);
  const changedChecksums = checksums(changed);
  const expectedChangedHash = crypto.createHash('sha256').update(expectedFiles[sibling]).digest('hex');
  assert.equal(changedChecksums[name], expectedChangedHash);
  assert.equal(changedChecksums[sibling], expectedChecksums[sibling]);
  assert.notEqual(changedChecksums[name], expectedChecksums[name]);
  assert.notDeepEqual(changedChecksums, expectedChecksums);

  const misplacedArchive = path.join(dir, 'misplaced.zip');
  createFixtureArchive(misplacedArchive, {
    'LeonidaRadio/en.json': expectedFiles[name],
    [sibling]: expectedFiles[sibling],
    [nested]: expectedFiles[nested],
  });
  const misplaced = extract(misplacedArchive, path.join(dir, 'misplaced'), { requireSingleRootFile: false });
  const misplacedChecksums = checksums(misplaced.target);
  assert.ok(Object.hasOwn(misplacedChecksums, 'LeonidaRadio/en.json'));
  assert.equal(Object.hasOwn(misplacedChecksums, name), false);
  assert.notDeepEqual(misplacedChecksums, expectedChecksums);
});

test('locale resources remain canonical UTF-8 LF bytes when checkout line endings are automatic', () => {
  const attributes = read('packaging/locales/.gitattributes').toString('utf8').split(/\r?\n/);
  for (const pattern of ['*.json', 'README.md']) {
    assert.ok(attributes.some(line => line === `${pattern} text eol=lf`), pattern);
  }
});

function walk(directory, visitor, base = directory) {
  for (const item of fs.readdirSync(directory, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))) {
    const full = path.join(directory, item.name);
    const relative = path.relative(base, full).replaceAll('\\', '/');
    visitor(relative, item, full);
    if (item.isDirectory()) walk(full, visitor, base);
  }
}

function checksums(directory) {
  const result = {};
  walk(directory, (relative, item, full) => {
    if (item.isFile()) {
      result[relative] = crypto.createHash('sha256').update(fs.readFileSync(full)).digest('hex');
    }
  });
  return result;
}

function normalizeLf(bytes) {
  return bytes.toString('utf8').replaceAll('\r\n', '\n');
}

function sha256Lf(bytes) {
  return crypto.createHash('sha256').update(normalizeLf(bytes), 'utf8').digest('hex');
}

function assertMinizLicenseBytes(bytes, context) {
  assert.equal(bytes.length > 0, true, context);
  const text = normalizeLf(bytes);
  assert.equal(sha256Lf(bytes), minizLicenseHashLf, `miniz 3.1.2 MIT license text (${context})`);
  assert.match(text, /Copyright 2013-2014 RAD Game Tools and Valve Software/, context);
  assert.match(text, /Permission is hereby granted, free of charge/, context);
}

const relativeInstallCheck = `const fs = require("node:fs");
const crypto = require("node:crypto");
const titles = { "zh-CN": "叠加层设置", "zh-TW": "疊加層設定", en: "Overlay settings" };
const localeBytes = ${JSON.stringify(localeBytes)};
const licenseBytes = ${JSON.stringify(licenseBytes)};
for (const locale of Object.keys(titles)) {
  const bytes = fs.readFileSync("./LeonidaRadio/locales/" + locale + ".json");
  const hash = crypto.createHash("sha256").update(bytes).digest("hex");
  const resource = JSON.parse(bytes.toString("utf8"));
  if (hash !== localeBytes[locale] || resource.locale !== locale || Object.keys(resource.messages).length !== 89 || resource.messages.title !== titles[locale]) process.exit(1);
}
const asi = fs.readFileSync("./LeonidaRadio.asi");
if (asi.readUInt16LE(0) !== 0x5a4d) process.exit(2);
if (fs.statSync("./LeonidaRadio/fonts/Maple.ttf").size !== 18594640) process.exit(3);
if (!fs.readFileSync("./LeonidaRadio/fonts/LICENSE.txt", "utf8").includes("SIL OPEN FONT LICENSE Version 1.1")) process.exit(4);
if (!fs.readFileSync("./LeonidaRadio/licenses/LeonidaRadio-GPL-3.0.txt", "utf8").includes("GNU GENERAL PUBLIC LICENSE")) process.exit(5);
if (!fs.readFileSync("./LeonidaRadio/README.md", "utf8").includes("ViceHook")) process.exit(6);
if (!fs.readFileSync("./LeonidaRadio/licenses/miniz-MIT.txt", "utf8").includes("Permission is hereby granted, free of charge")) process.exit(7);
for (const [installed, source] of Object.entries(licenseBytes)) {
  if (crypto.createHash("sha256").update(fs.readFileSync("./LeonidaRadio/" + installed)).digest("hex") !==
      crypto.createHash("sha256").update(fs.readFileSync("../../" + source)).digest("hex")) process.exit(8);
}
console.log("relative-install-ok");`;

function configureAndPackage(target) {
  const buildRoot = path.relative(root, target).replaceAll('\\', '/');
  const { sdkRoot, generator, generatorPlatform } = resolveAcceptanceInputs();
  const expectedRoot = path.join(root, 'CMakeLists.txt');
  assert.ok(fs.existsSync(expectedRoot), 'requires integrated root CMakeLists.txt containing #2');
  const rootSource = fs.readFileSync(expectedRoot, 'utf8');
  for (const token of ['project(LeonidaRadio', 'src/asi_entry.cpp', 'src/runtime/plugin_runtime.cpp']) {
    assert.ok(rootSource.includes(token), `production target requires ${token}`);
  }
  const configureArgs = ['-S', '.', '-B', buildRoot];
  if (generator) configureArgs.push('-G', generator);
  if (generatorPlatform) configureArgs.push('-A', generatorPlatform);
  configureArgs.push(
    '-DCMAKE_BUILD_TYPE=Release', '-DBUILD_TESTING=OFF',
    `-DLEONIDARADIO_VICEHOOK_SDK=${sdkRoot.replaceAll('\\', '/')}`,
    '-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Brepro',
    '-DCMAKE_SHARED_LINKER_FLAGS_RELEASE=/INCREMENTAL:NO /Brepro',
  );
  const configure = runDeveloperCommand(configureArgs);
  assert.equal(configure.status, 0, configure.stderr || configure.stdout);
  const build = runDeveloperCommand(['--build', buildRoot, '--config', 'Release', '--target', 'LeonidaRadio']);
  assert.equal(build.status, 0, build.stderr || build.stdout);
  const candidates = [
    path.join(target, 'LeonidaRadio.asi'),
    path.join(target, 'Release', 'LeonidaRadio.asi'),
  ];
  const asi = candidates.find(candidate => fs.existsSync(candidate));
  assert.ok(asi, `production target did not produce ${candidates.join(' or ')}`);
  assert.equal(fs.existsSync(path.join(path.dirname(asi), 'LeonidaRadio.ilk')), false,
    'Release production ASI must not retain incremental-link state beside the artifact');
  const buildState = fs.readdirSync(target, { recursive: true }).map(name => path.basename(String(name)));
  assert.equal(buildState.some(name => /^LeonidaRadio\.ilk$/i.test(name) || /^vc\d+\.pdb$/i.test(name)), false,
    'Release production build must not use incremental linking or compiler debug state');
  // Build the package from the production root. Its package target must use
  // the ASI from this same clean build, not a copied or separately supplied one.
  const packaged = runDeveloperCommand(
    ['--build', buildRoot, '--config', 'Release', '--target', 'package'], { timeout: 180000 });
  assert.equal(packaged.status, 0, packaged.stderr || packaged.stdout);
  const archiveDirectory = path.join(target, 'packaging', 'dist');
  const archive = path.join(archiveDirectory, manifest.archive.filename);
  assert.ok(fs.existsSync(archive), archive);
  assert.ok(!fs.readdirSync(archiveDirectory).some(name => name.endsWith('.partial')), 'no partial archive');
  return { asi, archive };
}

const pluginVocabulary = {
  title: ['叠加层设置', '疊加層設定', 'Overlay settings'],
  language: ['界面语言', '介面語言', 'Interface language'],
  subtitleLanguage: ['字幕语言', '字幕語言', 'Subtitle language'],
  followSystem: ['跟随系统', '跟隨系統', 'Follow system'],
  simplifiedChinese: ['简体中文', '簡體中文', 'Simplified Chinese'],
  traditionalChinese: ['繁體中文', '繁體中文', 'Traditional Chinese'],
  english: ['English', 'English', 'English'],
  resources: ['资源管理', '資源管理', 'Resources'],
  diagnostics: ['运行诊断', '執行診斷', 'Diagnostics'],
  radio: ['电台与播客', '電台與播客', 'Radio & podcasts'],
  music: ['音乐字幕', '音樂字幕', 'Music captions'],
  npc: ['行人对话', '行人對話', 'NPC dialogue'],
  police: ['警用无线电', '警用無線電', 'Police radio'],
  save: ['保存设置', '儲存設定', 'Save settings'],
  reset: ['恢复默认', '恢復預設', 'Reset defaults'],
  storageError: ['无法保存设置，更改仅在本次运行中生效。', '無法儲存設定，變更僅在本次執行中生效。', 'Could not save settings. Changes apply only to this session.'],
};
const demoWording = /离线演示|離線展示|OFFLINE DEMO|本地模拟|本機模擬|模拟资源|模擬資源|模拟态势|模擬態勢|模拟校验|模擬校驗|占位内容|佔位內容|simulated|simulation|placeholder|\bdemo\b/i;

test('packaged interface dictionaries are complete plugin vocabulary with independently pinned UTF-8 bytes', () => {
  assert.deepEqual(Object.keys(localeBytes), localeNames);
  assert.equal(localeVocabulary.length, 89);
  assert.equal(new Set(localeVocabulary).size, localeVocabulary.length);
  const expectedKeys = [...localeVocabulary].sort();
  for (const [index, locale] of localeNames.entries()) {
    const bytes = read(`packaging/locales/${locale}.json`);
    assert.equal(crypto.createHash('sha256').update(bytes).digest('hex'), localeBytes[locale], `${locale}.json original bytes`);
    assert.notEqual(bytes[0], 0xef, 'UTF-8 without BOM');
    assert.equal(bytes.includes(0x0d), false, 'canonical LF line endings');
    assert.equal(bytes.at(-1), 0x0a, 'trailing newline');
    const decoded = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
    const resource = JSON.parse(decoded);
    assert.deepEqual(Object.keys(resource), ['locale', 'messages']);
    assert.equal(resource.locale, locale);
    assert.deepEqual(Object.keys(resource.messages).sort(), expectedKeys);
    for (const [key, value] of Object.entries(resource.messages)) {
      assert.equal(typeof value, 'string', `${locale}.${key}`);
      assert.ok(value.trim(), `${locale}.${key} must be nonempty`);
      assert.doesNotMatch(value, demoWording, `${locale}.${key} must describe the plugin`);
    }
    for (const [key, translations] of Object.entries(pluginVocabulary)) {
      assert.equal(resource.messages[key], translations[index], `${locale}.${key}`);
    }
    for (const key of ['offline', 'simulated']) assert.equal(Object.hasOwn(resource.messages, key), false, key);
  }
  assert.equal(new Set(localeNames.map(locale => JSON.parse(read(`packaging/locales/${locale}.json`).toString('utf8')).messages.title)).size, 3);
  const contract = read('packaging/locales/README.md').toString('utf8');
  for (const [locale, digest] of Object.entries(localeBytes)) {
    assert.ok(contract.includes(`\`${locale}.json\``) && contract.includes(`\`${digest}\``), `${locale} contract hash`);
  }
  for (const token of ['#50', '#17', 'locale', 'messages', '89', 'UTF-8', 'LF']) assert.ok(contract.includes(token), token);
  for (const phrase of [
    '原生加载、系统语言检测、英语回退、手动选择持久化和即时切换由 `#17` 负责',
    '保留原字节进入归档',
    '不增删单个语言的独有键',
  ]) assert.ok(contract.includes(phrase), phrase);
});

test('manifest binds one ASI to the exact font, OFL, GPL, miniz MIT, installation guide and real locale resources', () => {
  assert.equal(manifest.schema_version, 2);
  assert.equal(manifest.executable, 'LeonidaRadio.asi');
  assert.equal(manifest.companion, 'LeonidaRadio');
  assert.equal(manifest.version, '0.1.0');
  assert.equal(manifest.archive.filename, 'LeonidaRadio-0.1.0-windows-x64-test.zip');
  assert.equal(manifest.archive.timestamp.join(','), '1980,1,1,0,0,0');
  assert.equal(manifest.archive.compression_level, 9);
  assert.ok(!manifest.files['ViceHook.dll']);
  assert.deepEqual(manifest.files, {
    'README.md': 'docs/installation.md',
    'locales/zh-CN.json': 'packaging/locales/zh-CN.json',
    'locales/zh-TW.json': 'packaging/locales/zh-TW.json',
    'locales/en.json': 'packaging/locales/en.json',
    'fonts/Maple.ttf': 'demos/hud/Maple.ttf',
    'fonts/LICENSE.txt': 'demos/hud/LICENSE.txt',
    'licenses/LeonidaRadio-GPL-3.0.txt': 'LICENSE',
    'licenses/miniz-MIT.txt': 'native/resources/third_party/miniz/LICENSE',
  });
  for (const source of Object.values(manifest.files)) {
    assert.ok(read(source).length > 0, source);
  }
  for (const required of ['fonts', 'locales', 'config', 'profiles', 'resources', 'overrides', 'cache', 'logs']) {
    assert.ok(manifest.directories.includes(required), required);
  }
  assert.deepEqual(manifest.licenses.map(item => [item.component, item.identifier]), [
    ['Maple Mono CN Regular', 'OFL-1.1'], ['LeonidaRadio', 'GPL-3.0-only'], ['miniz', 'MIT'],
  ]);
  for (const license of manifest.licenses) {
    assert.deepEqual(Object.keys(license).sort(), ['asset', 'component', 'identifier']);
    assert.ok(Object.hasOwn(manifest.files, license.asset), license.asset);
  }
  assert.equal(manifest.files[manifest.licenses[0].asset], 'demos/hud/LICENSE.txt');
  assert.equal(manifest.files[manifest.licenses[1].asset], 'LICENSE');
  assert.equal(manifest.files[manifest.licenses[2].asset], 'native/resources/third_party/miniz/LICENSE');
  const minizSource = read('native/resources/third_party/miniz/README.lock.md').toString('utf8');
  assert.ok(minizSource.includes('miniz 3.1.2') && minizSource.includes('77d0dce8627735138c51770d1799a1ef48f2117d'));
  assertMinizLicenseBytes(read(manifest.files[manifest.licenses[2].asset]), 'vendored miniz MIT text');
  const guide = read('docs/installation.md').toString('utf8');
  for (const phrase of ['ViceHook', 'LeonidaRadio.asi', 'LeonidaRadio/', 'locales', 'OFL 1.1', 'GPL 3.0', 'miniz', 'MIT', 'M8 · 待实测']) {
    assert.ok(guide.includes(phrase), phrase);
  }
  assert.ok(read('packaging/README.md').toString('utf8').includes('M8 · 待实测'));
  const packagingGuide = read('packaging/README.md').toString('utf8');
  for (const phrase of ['LEONIDARADIO_PACKAGE_CMAKE', 'LEONIDARADIO_PACKAGE_SDK', 'schema_version: 2', 'Python 3.14.6', 'zlib 1.3.2', '/INCREMENTAL:NO /Brepro']) {
    assert.ok(packagingGuide.includes(phrase), phrase);
  }
});

test('miniz license source check accepts LF and CRLF checkouts and rejects altered text', () => {
  const sourceText = normalizeLf(read('native/resources/third_party/miniz/LICENSE'));
  const lineEndings = {
    LF: Buffer.from(sourceText, 'utf8'),
    CRLF: Buffer.from(sourceText.replaceAll('\n', '\r\n'), 'utf8'),
  };
  for (const [name, bytes] of Object.entries(lineEndings)) {
    assertMinizLicenseBytes(bytes, name);
    assert.equal(normalizeLf(bytes), sourceText, `${name} preserves the exact license text`);
  }
  const alteredGrantText = sourceText.replace(
    'Permission is hereby granted, free of charge',
    'Permission is hereby denied, free of charge',
  );
  const mutations = [
    { name: 'append LF', bytes: Buffer.from(`${sourceText}altered\n`, 'utf8') },
    { name: 'append CRLF', bytes: Buffer.from(`${sourceText}altered\r\n`, 'utf8') },
    { name: 'replace grant LF', bytes: Buffer.from(alteredGrantText, 'utf8') },
    { name: 'replace grant CRLF', bytes: Buffer.from(alteredGrantText.replaceAll('\n', '\r\n'), 'utf8') },
  ];
  for (const { name, bytes } of mutations) {
    const normal = normalizeLf(bytes);
    assert.equal(normal !== sourceText, true, `${name} changes the license text`);
    assert.throws(() => assertMinizLicenseBytes(bytes, name), /miniz 3.1.2 MIT license text/, `${name} must fail`);
  }
});

test('archive source pins standard-library compression and fails closed without a validated production DLL', () => {
  const result = run(python, ['packaging/make_package.py', '--manifest', 'packaging/manifest.json', '--check-toolchain']);
  assert.equal(result.status, 0, result.stderr);
  assert.deepEqual(JSON.parse(result.stdout), { toolchain: manifest.archive.creator });
  const dir = cleanDirectory(path.join(scratch, 'invalid'));
  const rejected = run(python, [
    'packaging/make_package.py', '--manifest', 'packaging/manifest.json',
    '--stage', dir, '--output', path.join(dir, 'bad.zip'),
    '--source-root', '.', '--asi-source', 'tests/packaging.test.cjs',
  ]);
  assert.notEqual(rejected.status, 0);
  assert.match(rejected.stderr, /Production ASI must be the real LeonidaRadio target/);
  assert.equal(fs.existsSync(path.join(dir, 'bad.zip')), false);
});

test('packaging CTest entry registers the contents check and waits for the real production acceptance', () => {
  const wrapper = read('packaging/CMakeLists.txt').toString('utf8');
  assert.ok(wrapper.includes('LEONIDARADIO_PRODUCTION_ASI'));
  assert.ok(wrapper.includes('add_custom_target(package'));
  assert.ok(wrapper.includes('LeonidaRadio.Packaging.Acceptance'));
  assert.ok(wrapper.includes('LeonidaRadio.Packaging.Contents'));
  assert.ok(wrapper.includes('string(JSON package_executable GET'));
  assert.ok(wrapper.includes('string(JSON installed_relative MEMBER'));
  assert.ok(wrapper.includes('string(JSON empty_directory GET'));
  assert.ok(wrapper.includes('DEPENDS ${LEONIDARADIO_PACKAGE_DEPENDENCIES}'));
  assert.equal(/RENAME "LeonidaRadio\.asi"/.test(wrapper), false, 'installation names come from the manifest');
});

test('ctest registration forwards configured tools and never embeds a fixed host path', () => {
  const wrapper = read('packaging/CMakeLists.txt').toString('utf8');
  assert.ok(wrapper.includes('ENVIRONMENT_MODIFICATION'));
  for (const variable of [
    'LEONIDARADIO_PACKAGE_CMAKE', 'LEONIDARADIO_PACKAGE_PYTHON',
    'LEONIDARADIO_PACKAGE_SDK', 'LEONIDARADIO_VICEHOOK_SDK',
    'LEONIDARADIO_PACKAGE_GENERATOR', 'LEONIDARADIO_PACKAGE_GENERATOR_PLATFORM',
    'LEONIDARADIO_PACKAGE_DEVELOPER_COMMAND',
  ]) assert.ok(wrapper.includes(variable), variable);
  const testSource = read('tests/packaging.test.cjs').toString('utf8');
  assert.doesNotMatch(testSource, /[A-Za-z]:[\\/](?:Program Files|Porject)/i);
  assert.doesNotMatch(testSource, /Visual Studio[\\/]\d+/i);
  assert.doesNotMatch(testSource, /\b(?:vsDevCmd|vcvars64)\.bat\b/i);
  assert.doesNotMatch(testSource, /\bninja\.exe\b/i);
  assert.doesNotMatch(wrapper, /[A-Za-z]:[\\/]/);
  assert.doesNotMatch(wrapper, /Visual Studio/i);
  assert.ok(testSource.includes('LEONIDARADIO_PACKAGE_CMAKE'));
  assert.ok(testSource.includes('LEONIDARADIO_PACKAGE_SDK'));
});

test('root archive target builds the standalone packaging entry from this clean production output', () => {
  const rootSource = read('CMakeLists.txt').toString('utf8');
  assert.ok(rootSource.includes('add_custom_target(package'), 'production root registers its package target');
  assert.ok(rootSource.includes('$<TARGET_FILE:LeonidaRadio>'),
    'package receives the ASI target from the same build');
  assert.ok(/DEPENDS LeonidaRadio\b/.test(rootSource), 'package builds only after its production target');
  assert.ok(rootSource.includes('${CMAKE_CURRENT_SOURCE_DIR}/packaging'), 'package configures the manifest-driven entry');
  assert.ok(rootSource.includes('require_release_package.cmake'),
    'root package rejects non-Release configurations before invoking the archive entry');
  assert.ok(rootSource.includes('"-DROOT_CONFIG=$<CONFIG>"'), 'guard checks the selected build configuration');
});

test('multi-config root package rejects default and Debug calls and still packages Release output',
  { skip: !process.env.LEONIDARADIO_PACKAGE_SDK
      ? 'requires LEONIDARADIO_PACKAGE_SDK for an actual multi-config production build'
      : !/Visual Studio/i.test(process.env.LEONIDARADIO_PACKAGE_GENERATOR || '')
        ? 'requires LEONIDARADIO_PACKAGE_GENERATOR set to a Visual Studio multi-config generator' : false }, () => {
  const target = cleanDirectory(path.join(scratch, 'root-multiconfig-package'));
  const buildRoot = path.relative(root, target).replaceAll('\\', '/');
  const { sdkRoot, generator, generatorPlatform } = resolveAcceptanceInputs();
  const testEnvironment = { ...process.env, LEONIDARADIO_PACKAGE_PYTHON: python };
  const configureArgs = ['-S', '.', '-B', buildRoot, '-G', generator];
  if (generatorPlatform) configureArgs.push('-A', generatorPlatform);
  configureArgs.push('-DBUILD_TESTING=OFF', `-DLEONIDARADIO_VICEHOOK_SDK=${sdkRoot.replaceAll('\\', '/')}`);
  const configure = runDeveloperCommand(configureArgs, { timeout: 180000, env: testEnvironment });
  assert.equal(configure.status, 0, configure.stderr || configure.stdout);
  const cache = fs.readFileSync(path.join(target, 'CMakeCache.txt'), 'utf8');
  assert.match(cache, /^CMAKE_CONFIGURATION_TYPES:STRING=.*Debug.*Release/m,
    'this regression requires a multi-config build tree');

  for (const args of [
    ['--build', buildRoot, '--target', 'package'],
    ['--build', buildRoot, '--config', 'Debug', '--target', 'package'],
  ]) {
    const attempted = runDeveloperCommand(args, { timeout: 180000, env: testEnvironment });
    assert.notEqual(attempted.status, 0, 'non-Release root package call must fail');
    const output = `${attempted.stdout || ''}\n${attempted.stderr || ''}`;
    assert.match(output, /root package target only packages Release production output/i);
    assert.ok(output.includes('--config Release --target package'),
      'failure names the supported multi-config Release invocation');
    assert.equal(fs.existsSync(path.join(target, 'packaging', 'dist')), false,
      'failed non-Release call must not produce or leave an archive');
  }
  assert.ok(fs.existsSync(path.join(target, 'Debug', 'LeonidaRadio.asi')),
    'normal Debug ASI development builds remain available');

  const releaseBuild = runDeveloperCommand(
    ['--build', buildRoot, '--config', 'Release', '--target', 'LeonidaRadio'],
    { timeout: 180000, env: testEnvironment });
  assert.equal(releaseBuild.status, 0, releaseBuild.stderr || releaseBuild.stdout);
  const releaseAsi = path.join(target, 'Release', 'LeonidaRadio.asi');
  assert.ok(fs.existsSync(releaseAsi));
  assert.equal(fs.existsSync(path.join(target, 'Debug', 'LeonidaRadio.asi')), true,
    'building Release does not remove the normal Debug ASI');
  assert.notEqual(shaAbsolute(releaseAsi), shaAbsolute(path.join(target, 'Debug', 'LeonidaRadio.asi')));
  const packaged = runDeveloperCommand(
    ['--build', buildRoot, '--config', 'Release', '--target', 'package'],
    { timeout: 180000, env: testEnvironment });
  assert.equal(packaged.status, 0, packaged.stderr || packaged.stdout);
  const archive = path.join(target, 'packaging', 'dist', manifest.archive.filename);
  assert.ok(fs.existsSync(archive), archive);
  const extracted = extract(archive, path.join(target, 'extracted'));
  assert.equal(shaAbsolute(path.join(extracted.target, manifest.executable)), shaAbsolute(releaseAsi),
    'root package consumes the Release ASI, not the Debug build output');
});

test('the package target installs only whitelisted content, writes the ZIP under dist, and rejects wrong ASI',
  { skip: !prebuiltRealAsi
    ? 'set LEONIDARADIO_PREBUILT_ASI to a real Release-built LeonidaRadio.asi for the independent install contract'
    : !fs.existsSync(prebuiltRealAsi) && `${prebuiltRealAsi} was not found` }, () => {
  const dir = cleanDirectory(path.join(scratch, 'install-contract'));
  const asi = prebuiltRealAsi;
  const build = path.join(dir, 'package');
  const configure = run(cmake, [
    '-S', 'packaging', '-B', build,
    `-DLEONIDARADIO_PRODUCTION_ASI=${asi.replaceAll('\\', '/')}`,
  ]);
  assert.equal(configure.status, 0, configure.stderr || configure.stdout);
  const install = path.join(dir, 'install-root');
  const installed = run(cmake, ['--install', build, '--prefix', install]);
  assert.equal(installed.status, 0, installed.stderr || installed.stdout);
  const layout = expectedInstalledLayout(manifest);
  assert.deepEqual(treePaths(install), layout);
  assert.equal(shaAbsolute(path.join(install, 'LeonidaRadio.asi')), shaAbsolute(asi));
  for (const locale of localeNames) {
    const installedBytes = fs.readFileSync(path.join(install, 'LeonidaRadio/locales', `${locale}.json`));
    assert.equal(crypto.createHash('sha256').update(installedBytes).digest('hex'), localeBytes[locale], `${locale}.json original bytes`);
  }
  const built = run(cmake, ['--build', build, '--target', 'package']);
  assert.equal(built.status, 0, built.stderr || built.stdout);
  const archive = path.join(build, 'dist', manifest.archive.filename);
  assert.ok(fs.existsSync(archive), archive);
  assert.ok(!fs.readdirSync(path.dirname(archive)).some(name => name.endsWith('.partial')));
  assert.equal(fs.existsSync(path.join(install, 'dist')), false);
  const extracted = extract(archive, path.join(dir, 'extract-contract'));
  assert.deepEqual(treePaths(extracted.target), layout);
  assert.equal(shaAbsolute(path.join(extracted.target, 'LeonidaRadio.asi')), shaAbsolute(asi));
  for (const locale of localeNames) {
    assert.equal(shaAbsolute(path.join(extracted.target, 'LeonidaRadio/locales', `${locale}.json`)), localeBytes[locale]);
  }
  for (const relative of layout.directories) assert.ok(fs.statSync(path.join(extracted.target, relative)).isDirectory(), relative);
});

test('packaging project rejects a missing Python interpreter at configuration time', () => {
  const dir = cleanDirectory(path.join(scratch, 'missing-python'));
  const configure = run(cmake, [
    '-S', 'packaging', '-B', path.join(dir, 'build'), '-G', 'Ninja',
    '-DLEONIDARADIO_PRODUCTION_ASI=tests/packaging.test.cjs',
    `-DLEONIDARADIO_PACKAGE_PYTHON=${path.join(dir, 'absent-python.exe')}`,
  ]);
  assert.notEqual(configure.status, 0);
  assert.match(`${configure.stderr || ''}\n${configure.stdout || ''}`, /Python 3\.14\.6[^\n]*(not found|missing|executable)/i,
    'missing interpreter has a direct diagnostic');
  assert.equal(fs.existsSync(path.join(dir, 'build', 'dist')), false);
});

test('manifest is the single source of installed files, empty directories and package dependencies',
  { skip: !prebuiltRealAsi ? 'requires LEONIDARADIO_PREBUILT_ASI for the independent installation harness' : false }, () => {
  const dir = cleanDirectory(path.join(scratch, 'manifest-harness'));
  const source = path.join(dir, 'source');
  fs.cpSync(path.join(root, 'packaging'), path.join(source, 'packaging'), { recursive: true });
  for (const relative of [
    'docs/installation.md', 'demos/hud/Maple.ttf', 'demos/hud/LICENSE.txt', 'LICENSE',
  ]) {
    fs.mkdirSync(path.dirname(path.join(source, relative)), { recursive: true });
    fs.copyFileSync(path.join(root, relative), path.join(source, relative));
  }
  fs.copyFileSync(prebuiltRealAsi, path.join(source, 'LeonidaRadio.asi'));
  fs.mkdirSync(path.join(source, 'extras'), { recursive: true });
  fs.writeFileSync(path.join(source, 'extras', 'probe.txt'), 'manifest probe\n');
  const probe = JSON.parse(JSON.stringify(manifest));
  probe.archive.filename = 'probe-manifest.zip';
  probe.companion = 'Probe';
  probe.files = { 'docs/probe.txt': 'extras/probe.txt' };
  probe.directories = ['empty-a', 'nested/empty-b'];
  probe.licenses = [];
  fs.writeFileSync(path.join(source, 'packaging', 'manifest.json'), `${JSON.stringify(probe, null, 2)}\n`);
  const build = path.join(dir, 'build');
  const configure = run(cmake, [
    '-S', path.join(source, 'packaging'), '-B', build,
    `-DLEONIDARADIO_PRODUCTION_ASI=${path.join(source, 'LeonidaRadio.asi').replaceAll('\\', '/')}`,
  ]);
  assert.equal(configure.status, 0, configure.stderr || configure.stdout);
  const built = run(cmake, ['--build', build, '--target', 'package']);
  assert.equal(built.status, 0, built.stderr || built.stdout);
  const archive = path.join(build, 'dist', probe.archive.filename);
  assert.ok(fs.existsSync(archive), archive);
  const extracted = extract(archive, path.join(dir, 'extracted'));
  assert.deepEqual(treePaths(extracted.target), {
    files: ['LeonidaRadio.asi', 'Probe/docs/probe.txt'],
    directories: ['Probe', 'Probe/docs', 'Probe/empty-a', 'Probe/nested', 'Probe/nested/empty-b'],
  });
  assert.equal(shaAbsolute(path.join(extracted.target, 'LeonidaRadio.asi')), shaAbsolute(prebuiltRealAsi));
  const projectFiles = fs.readdirSync(build, { recursive: true })
    .map(name => path.join(build, String(name)))
    .filter(file => path.basename(file) === 'package.vcxproj' || path.basename(file) === 'build.make');
  assert.ok(projectFiles.length > 0, 'generated package project or makefile');
  const gen = projectFiles.map(file => fs.readFileSync(file, 'utf8')).join('\n');
  for (const dependency of [
    'LeonidaRadio.asi', 'manifest.json', 'make_package.py', 'extras/probe.txt',
  ]) assert.ok(gen.replaceAll('\\', '/').includes(dependency), `package target dependency: ${dependency}`);
});

test('invalid ASI is rejected at configuration or packaging with diagnostics and no archive residue', () => {
  const dir = cleanDirectory(path.join(scratch, 'invalid-asi-contract'));
  const wrongInput = path.join(dir, 'input', manifest.executable);
  fs.mkdirSync(path.dirname(wrongInput), { recursive: true });
  fs.writeFileSync(wrongInput, Buffer.concat([Buffer.from('MZ'), Buffer.alloc(254)]));
  const build = path.join(dir, 'build');
  const dist = path.join(build, 'dist');
  const configure = run(cmake, [
    '-S', 'packaging', '-B', build,
    `-DLEONIDARADIO_PRODUCTION_ASI=${wrongInput.replaceAll('\\', '/')}`,
  ]);
  if (configure.status !== 0) {
    assertRejectedWithDiagnostics(configure, [dir]);
    return;
  }
  fs.mkdirSync(dist, { recursive: true });
  fs.writeFileSync(path.join(dist, manifest.archive.filename), 'stale archive from an earlier run');
  fs.writeFileSync(path.join(dist, `${manifest.archive.filename}.old.partial`), 'stale partial from an earlier run');
  const rejected = run(cmake, ['--build', build, '--target', 'package'], { timeout: 180000 });
  assertRejectedWithDiagnostics(rejected, [dist]);
});

test('packaging rejects an incomplete stage without writing an archive', () => {
  const dir = cleanDirectory(path.join(scratch, 'invalid-dll'));
  const result = run(cmake, [
    'packaging/make_package.py', '--manifest', 'packaging/manifest.json',
    '--stage', dir, '--output', path.join(dir, manifest.archive.filename),
    '--source-root', '.', '--asi-source', path.join(dir, manifest.executable),
  ]);
  assertRejectedWithDiagnostics(result, [dir]);
  assert.equal(fs.existsSync(path.join(dir, manifest.archive.filename)), false);
});

test('two clean real production builds package byte-identically, extract into empty dirs, and read relative to their root',
  { skip: process.env.LEONIDARADIO_PACKAGE_ACCEPTANCE !== '1' && 'requires integrated production root CMake containing #2' }, () => {
    resolveAcceptanceInputs();
    assert.ok(fs.existsSync(path.join(root, 'CMakeLists.txt')), 'cannot run formal ASI packaging acceptance before #2 is merged into this worktree');
    cleanDirectory(acceptanceRoot);
    const built = [];
    const hashes = [];
    const asiHashes = [];
    for (let run = 1; run <= 2; ++run) {
      const target = cleanDirectory(path.join(acceptanceRoot, `production-${run}`));
      const result = configureAndPackage(target);
      built.push(result);
      hashes.push(shaAbsolute(result.archive));
      asiHashes.push(shaAbsolute(result.asi));
      console.log(`production build ${run}: ASI SHA-256=${asiHashes[run - 1]}, ZIP SHA-256=${hashes[run - 1]}`);
    }
      assert.equal(asiHashes[0], asiHashes[1], 'two clean /Brepro builds produce identical Release ASI bytes');
      assert.equal(hashes[0], hashes[1], 'two clean builds produce identical ZIP bytes');
      let firstContents;
      let firstDirectorySet;
      for (const [index, result] of built.entries()) {
        const asiHash = shaAbsolute(result.asi);
        const { target, relative } = extract(result.archive, path.join(acceptanceRoot, `run-${index + 1}`));
        assert.deepEqual(fs.readdirSync(target).sort(), ['LeonidaRadio', 'LeonidaRadio.asi']);
        assert.equal(sha(path.join(relative, 'LeonidaRadio.asi')), asiHash, 'packed ASI is byte-identical to the freshly built production target');
        const entry = fs.readFileSync(path.join(target, 'LeonidaRadio.asi'));
        assert.equal(entry.subarray(0, 2).toString('ascii'), 'MZ');
        const pe = entry.readUInt32LE(0x3c);
        assert.equal(entry.subarray(pe, pe + 4).toString('ascii'), 'PE\0\0');
        assert.equal(entry.readUInt16LE(pe + 4), 0x8664);
        assert.ok(entry.readUInt16LE(pe + 22) & 0x2000);
        assert.ok(!fs.readdirSync(target, { recursive: true }).some(name => /fake|vicehook\.dll/i.test(name)), 'no test host in archive');
        for (const [file, source] of Object.entries(manifest.files)) {
          const installed = `LeonidaRadio/${file}`;
          assert.ok(fs.existsSync(path.join(target, installed)), installed);
          assert.equal(sha(path.join(relative, installed)), sha(source), `${installed} matches ${source}`);
        }
        for (const dir of manifest.directories) assert.ok(fs.statSync(path.join(target, 'LeonidaRadio', dir)).isDirectory(), dir);
        const contents = checksums(target);
        const dirs = [];
        walk(target, (name, item) => { if (item.isDirectory()) dirs.push(name); });
        if (index === 0) { firstContents = contents; firstDirectorySet = dirs; }
        else { assert.deepEqual(contents, firstContents); assert.deepEqual(dirs, firstDirectorySet); }
        const relativeRead = run(node, ['-e', relativeInstallCheck], { cwd: target, timeout: 5000 });
        assert.equal(relativeRead.status, 0, relativeRead.stderr || relativeRead.stdout);
        assert.equal(relativeRead.stdout.trim(), 'relative-install-ok');
      }
      const zip = built[0].archive;
      assert.equal(fs.existsSync(`${zip}.partial`), false);
      console.log(`production packaging passed: 2 clean builds, archive=${path.relative(root, zip).replaceAll('\\', '/')}, files=${Object.keys(firstContents).length}`);
  });
