const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const vm = require('node:vm');
const cp = require('node:child_process');

const root = path.resolve(__dirname, '..');
const cmake = 'C:/Program Files/CMake/bin/cmake.exe';
const ninja = 'C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe';
const vsDevCmd = 'C:/Program Files/Microsoft Visual Studio/18/Community/Common7/Tools/VsDevCmd.bat';
const node = process.execPath;
const python = process.env.LEONIDARADIO_PACKAGE_PYTHON || 'python';
const localeNames = ['zh-CN', 'zh-TW', 'en'];
const read = relative => fs.readFileSync(path.join(root, relative));
const sha = relative => crypto.createHash('sha256').update(read(relative)).digest('hex');
const shaAbsolute = file => crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex');
const text = relative => read(relative).toString('utf8').replace(/^\uFEFF/, '');
const manifest = JSON.parse(read('packaging/manifest.json'));
const scratch = path.join(root, '.tmp', 'issue50-tests', `${process.pid}-${Date.now()}`);
const acceptanceRoot = path.join(root, '.tmp', 'issue-50-acceptance');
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
  const line = [
    `call "${vsDevCmd}" -arch=x64 -host_arch=x64 >nul`,
    `"${cmake}" ${args.map(value => `"${value}"`).join(' ')}`,
  ].join(' && ');
  return run('cmd.exe', ['/d', '/s', '/c', line], { timeout: 180000, ...options });
}

function cleanDirectory(target) {
  assert.ok(target.startsWith(`${root}${path.sep}.tmp${path.sep}`), target);
  fs.rmSync(target, { recursive: true, force: true });
  fs.mkdirSync(target, { recursive: true });
  return target;
}

function extract(archive, base) {
  const target = cleanDirectory(path.join(base, 'extract', path.basename(archive, '.zip')));
  const relative = path.relative(root, target).replaceAll('\\', '/');
  const archiveFromTarget = path.relative(target, archive).replaceAll('\\', '/');
  const result = run(cmake, ['-E', 'tar', 'xf', archiveFromTarget], { cwd: target });
  assert.equal(result.status, 0, result.stderr || result.stdout);
  assert.equal(fs.readdirSync(target).filter(name => fs.statSync(path.join(target, name)).isFile()).length, 1);
  return { target, relative };
}

function walk(directory, visitor) {
  for (const item of fs.readdirSync(directory, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))) {
    const full = path.join(directory, item.name);
    const relative = path.relative(directory, full).replaceAll('\\', '/');
    visitor(relative, item, full);
    if (item.isDirectory()) walk(full, visitor);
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

function hudCatalogs() {
  const source = text('demos/hud/settings.js').replace(
    'const languages = {', 'const languages = globalThis.__languages = {');
  const sandbox = {
    window: {}, navigator: { languages: [] }, Intl,
    document: { readyState: 'loading', addEventListener() {} },
  };
  vm.runInNewContext(source, sandbox, { filename: 'demos/hud/settings.js' });
  return sandbox.__languages;
}

const relativeInstallCheck = `const fs = require("node:fs");
const titles = { "zh-CN": "叠加层设置", "zh-TW": "疊加層設定", en: "Overlay settings" };
for (const locale of Object.keys(titles)) {
  const resource = JSON.parse(fs.readFileSync("./LeonidaRadio/locales/" + locale + ".json", "utf8"));
  if (resource.locale !== locale || Object.keys(resource.messages).length !== 86 || resource.messages.title !== titles[locale]) process.exit(1);
}
const asi = fs.readFileSync("./LeonidaRadio.asi");
if (asi.readUInt16LE(0) !== 0x5a4d) process.exit(2);
if (fs.statSync("./LeonidaRadio/fonts/Maple.ttf").size !== 18594640) process.exit(3);
if (!fs.readFileSync("./LeonidaRadio/fonts/LICENSE.txt", "utf8").includes("SIL OPEN FONT LICENSE Version 1.1")) process.exit(4);
if (!fs.readFileSync("./LeonidaRadio/licenses/LeonidaRadio-GPL-3.0.txt", "utf8").includes("GNU GENERAL PUBLIC LICENSE")) process.exit(5);
if (!fs.readFileSync("./LeonidaRadio/README.md", "utf8").includes("ViceHook")) process.exit(6);
console.log("relative-install-ok");`;

function configureAndPackage(target) {
  const buildRoot = path.relative(root, target).replaceAll('\\', '/');
  const expectedRoot = path.join(root, 'CMakeLists.txt');
  assert.ok(fs.existsSync(expectedRoot), 'requires integrated root CMakeLists.txt containing #2');
  const rootSource = fs.readFileSync(expectedRoot, 'utf8');
  for (const token of ['project(LeonidaRadio', 'src/asi_entry.cpp', 'src/runtime/plugin_runtime.cpp']) {
    assert.ok(rootSource.includes(token), `production target requires ${token}`);
  }
  const configure = runDeveloperCommand([
    '-S', '.', '-B', buildRoot, '-G', 'Ninja',
    `-DCMAKE_MAKE_PROGRAM=${ninja}`,
    '-DCMAKE_BUILD_TYPE=Release', '-DBUILD_TESTING=OFF',
    '-DLEONIDARADIO_VICEHOOK_SDK=F:/Porject/LeonidaRadio/.tmp/vicehook/SDK',
    '-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Brepro',
    '-DCMAKE_SHARED_LINKER_FLAGS_RELEASE=/Brepro',
  ]);
  assert.equal(configure.status, 0, configure.stderr || configure.stdout);
  const build = runDeveloperCommand(['--build', buildRoot, '--target', 'LeonidaRadio']);
  assert.equal(build.status, 0, build.stderr || build.stdout);
  const asi = path.join(target, 'LeonidaRadio.asi');
  assert.ok(fs.existsSync(asi), asi);
  const packageBuild = path.join(target, 'package');
  const configurePackage = run(cmake, [
    '-S', 'packaging', '-B', path.relative(root, packageBuild).replaceAll('\\', '/'),
    `-DLEONIDARADIO_PRODUCTION_ASI=${asi.replaceAll('\\', '/')}`,
  ]);
  assert.equal(configurePackage.status, 0, configurePackage.stderr || configurePackage.stdout);
  const packaged = run(cmake, ['--build', packageBuild, '--target', 'package'], { timeout: 180000 });
  assert.equal(packaged.status, 0, packaged.stderr || packaged.stdout);
  const archiveDirectory = path.join(packageBuild, 'dist');
  const archive = path.join(archiveDirectory, manifest.archive.filename);
  assert.ok(fs.existsSync(archive), archive);
  assert.ok(!fs.readdirSync(archiveDirectory).some(name => name.endsWith('.partial')), 'no partial archive');
  return { asi, archive };
}

test('three real interface locales are complete and come from the existing HUD dictionary', () => {
  const catalogs = hudCatalogs();
  assert.deepEqual(Object.keys(catalogs).sort(), [...localeNames].sort());
  const keySets = localeNames.map(locale => {
    assert.ok(catalogs[locale].title);
    assert.equal(typeof catalogs[locale].title, 'string');
    return Object.keys(catalogs[locale]).sort().join(',');
  });
  assert.equal(new Set(keySets).size, 1);
  assert.equal(keySets[0].split(',').length, 86);
  for (const locale of localeNames) {
    const actual = JSON.parse(read(`packaging/locales/${locale}.json`).toString('utf8'));
    assert.equal(actual.locale, locale);
    assert.equal(JSON.stringify(actual.messages), JSON.stringify(catalogs[locale]));
    assert.ok(Object.values(actual.messages).every(value => typeof value === 'string' && value.trim()));
  }
  assert.deepEqual(localeNames.map(locale => JSON.parse(read(`packaging/locales/${locale}.json`).toString('utf8')).messages.title),
    ['叠加层设置', '疊加層設定', 'Overlay settings']);
});

test('manifest binds one ASI to the exact font, OFL, GPL, installation guide and real locale resources', () => {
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
  });
  for (const source of Object.values(manifest.files)) {
    assert.ok(read(source).length > 0, source);
  }
  for (const required of ['fonts', 'locales', 'config', 'profiles', 'resources', 'overrides', 'cache', 'logs']) {
    assert.ok(manifest.directories.includes(required), required);
  }
  assert.deepEqual(manifest.licenses.map(item => [item.component, item.identifier]), [
    ['Maple Mono CN Regular', 'OFL-1.1'], ['LeonidaRadio', 'GPL-3.0-only'],
  ]);
  assert.equal(manifest.licenses[0].source, 'demos/hud/LICENSE.txt');
  assert.equal(manifest.licenses[1].source, 'LICENSE');
  const guide = read('docs/installation.md').toString('utf8');
  for (const phrase of ['ViceHook', 'LeonidaRadio.asi', 'LeonidaRadio/', 'locales', 'OFL 1.1', 'GPL 3.0', 'M8 · 待实测']) {
    assert.ok(guide.includes(phrase), phrase);
  }
  assert.ok(read('packaging/README.md').toString('utf8').includes('M8 · 待实测'));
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
  assert.ok(wrapper.includes('install(FILES'));
  assert.ok(wrapper.includes('RENAME "LeonidaRadio.asi"'));
});

test('the package target installs only whitelisted content, writes the ZIP under dist, and rejects wrong ASI',
  { skip: !prebuiltRealAsi
    ? 'set LEONIDARADIO_PREBUILT_ASI to a real Release-built LeonidaRadio.asi for the independent install contract'
    : !fs.existsSync(prebuiltRealAsi) && `${prebuiltRealAsi} was not found` }, () => {
  const dir = cleanDirectory(path.join(scratch, 'install-contract'));
  const asi = prebuiltRealAsi;
  const build = path.join(dir, 'package');
  const configure = run(cmake, [
    '-S', 'packaging', '-B', build, '-G', 'Ninja',
    `-DCMAKE_MAKE_PROGRAM=${ninja}`,
    `-DLEONIDARADIO_PRODUCTION_ASI=${asi.replaceAll('\\', '/')}`,
  ]);
  assert.equal(configure.status, 0, configure.stderr || configure.stdout);
  const install = path.join(dir, 'install-root');
  const installed = run(cmake, ['--install', build, '--prefix', install]);
  assert.equal(installed.status, 0, installed.stderr || installed.stdout);
  assert.deepEqual(fs.readdirSync(install).sort(), ['LeonidaRadio', 'LeonidaRadio.asi']);
  assert.equal(shaAbsolute(path.join(install, 'LeonidaRadio.asi')), shaAbsolute(asi));
  for (const locale of localeNames) {
    const installedLocale = JSON.parse(fs.readFileSync(path.join(install, 'LeonidaRadio/locales', `${locale}.json`), 'utf8'));
    assert.equal(installedLocale.locale, locale);
    assert.equal(Object.keys(installedLocale.messages).length, 86);
  }
  assert.ok(fs.statSync(path.join(install, 'LeonidaRadio/resources')).isDirectory());
  const built = run(cmake, ['--build', build, '--target', 'package']);
  assert.equal(built.status, 0, built.stderr || built.stdout);
  const archive = path.join(build, 'dist', manifest.archive.filename);
  assert.ok(fs.existsSync(archive), archive);
  assert.ok(!fs.readdirSync(path.dirname(archive)).some(name => name.endsWith('.partial')));
  assert.equal(fs.existsSync(path.join(install, 'dist')), false);
  const extracted = extract(archive, path.join(dir, 'extract-contract'));
  assert.deepEqual(fs.readdirSync(extracted.target).sort(), ['LeonidaRadio', 'LeonidaRadio.asi']);
  assert.equal(shaAbsolute(path.join(extracted.target, 'LeonidaRadio.asi')), shaAbsolute(asi));

  const wrongInput = path.join(dir, 'wrong-asi', 'LeonidaRadio.asi');
  fs.mkdirSync(path.dirname(wrongInput), { recursive: true });
  fs.writeFileSync(wrongInput, Buffer.concat([Buffer.from('MZ'), Buffer.alloc(254)]));
  const wrongBuild = path.join(dir, 'wrong-package');
  const configureWrong = run(cmake, [
    '-S', 'packaging', '-B', wrongBuild, '-G', 'Ninja',
    `-DCMAKE_MAKE_PROGRAM=${ninja}`,
    `-DLEONIDARADIO_PRODUCTION_ASI=${wrongInput}`,
  ]);
  assert.equal(configureWrong.status, 0, configureWrong.stderr || configureWrong.stdout);
  const wrongDist = path.join(wrongBuild, 'dist');
  fs.mkdirSync(wrongDist, { recursive: true });
  fs.writeFileSync(path.join(wrongDist, manifest.archive.filename), 'stale archive from an earlier run');
  const rejected = run(cmake, ['--build', wrongBuild, '--target', 'package']);
  assert.notEqual(rejected.status, 0);
  assert.match(rejected.stderr + rejected.stdout, /PACKAGING FAILED: Production ASI has no PE header/);
  assert.ok(!fs.existsSync(wrongDist) || !fs.readdirSync(wrongDist).some(name => name.endsWith('.zip') || name.endsWith('.partial')));
});

test('packaging rejects a non-DLL input instead of writing an archive', () => {
  const dir = cleanDirectory(path.join(scratch, 'invalid-dll'));
  const result = run(cmake, [
    'packaging/make_package.py', '--manifest', 'packaging/manifest.json',
    '--stage', dir, '--output', path.join(dir, manifest.archive.filename),
    '--source-root', '.', '--asi-source', path.join(dir, manifest.executable),
  ]);
  assert.notEqual(result.status, 0);
  assert.equal(fs.existsSync(path.join(dir, manifest.archive.filename)), false);
});

test('two clean real production builds package byte-identically, extract into empty dirs, and read relative to their root',
  { skip: process.env.LEONIDARADIO_PACKAGE_ACCEPTANCE !== '1' && 'requires integrated production root CMake containing #2' }, () => {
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
