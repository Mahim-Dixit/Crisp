import assert from 'node:assert/strict';
import { mkdtemp, readFile, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { createRequire } from 'node:module';
import { execFileSync } from 'node:child_process';
const require = createRequire(import.meta.url);
let ts;
try { ts = require('typescript'); } catch {
  const globalRoot = execFileSync('npm', ['root', '-g'], { encoding: 'utf8' }).trim();
  ts = require(join(globalRoot, 'typescript'));
}

const root = new URL('../src/', import.meta.url);
const normalize = (value) => {
  if (value instanceof Uint8Array) return [...value];
  if (Array.isArray(value)) return value.map(normalize);
  if (value && typeof value === 'object') return Object.fromEntries(Object.entries(value).map(([key, child]) => [key, normalize(child)]));
  return value;
};
const scratch = await mkdtemp(join(tmpdir(), 'crisp-codec-'));

async function transpile(relativePath, outputPath, moduleSpecifierRewrites = []) {
  const source = await readFile(new URL(relativePath, root), 'utf8');
  const result = ts.transpileModule(source, {
    fileName: relativePath,
    reportDiagnostics: true,
    compilerOptions: {
      target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.ES2022,
      jsx: ts.JsxEmit.ReactJSX,
      verbatimModuleSyntax: true,
    },
  });
  const errors = (result.diagnostics ?? []).filter((d) => d.category === ts.DiagnosticCategory.Error);
  assert.equal(errors.length, 0, errors.map((d) => ts.flattenDiagnosticMessageText(d.messageText, '\n')).join('\n'));
  let output = result.outputText;
  for (const [from, to] of moduleSpecifierRewrites) output = output.replaceAll(from, to);
  await writeFile(outputPath, output, 'utf8');
}

try {
  await transpile('crisp/protocol.ts', join(scratch, 'protocol.mjs'));
  await transpile('crisp/value-ui.ts', join(scratch, 'value-ui.mjs'), [["'./protocol'", "'./protocol.mjs'"]]);
  // Parse every application module too; this is syntax validation, not a substitute for tsc type-checking.
  for (const file of ['App.tsx', 'main.tsx']) {
    await transpile(file, join(scratch, `${file.replaceAll('/', '_')}.mjs`));
  }
  const clientSource = await readFile(new URL('crisp/client.ts', root), 'utf8');
  const clientTranspiled = ts.transpileModule(clientSource, {
    fileName: 'crisp/client.ts', reportDiagnostics: true,
    compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ES2022, verbatimModuleSyntax: true },
  });
  const clientErrors = (clientTranspiled.diagnostics ?? []).filter((d) => d.category === ts.DiagnosticCategory.Error);
  assert.equal(clientErrors.length, 0, clientErrors.map((d) => ts.flattenDiagnosticMessageText(d.messageText, '\n')).join('\n'));
  await writeFile(join(scratch, 'client.mjs'), clientTranspiled.outputText
    .replaceAll("'./protocol'", "'./protocol.mjs'")
    .replaceAll('import.meta.env', '({})'), 'utf8');

  const protocol = await import(pathToFileURL(join(scratch, 'protocol.mjs')).href);
  const ui = await import(pathToFileURL(join(scratch, 'value-ui.mjs')).href);
  const { BinaryReader, BinaryWriter, Kind, decodeFrame, encodeFrame, readValue, writeValue } = protocol;
  const values = [
    { type: 'null' },
    { type: 'boolean', value: true },
    { type: 'int64', value: -(1n << 63n) },
    { type: 'uint64', value: (1n << 64n) - 1n },
    { type: 'float64', value: 3.141592653589793 },
    { type: 'string', value: 'CRISP μ-data' },
    { type: 'bytes', value: new Uint8Array([0, 1, 127, 255]) },
    { type: 'array', items: [{ type: 'int64', value: 12n }, { type: 'string', value: 'x' }] },
    { type: 'record', fields: { 'field.with.dot': { type: 'boolean', value: false } } },
    { type: 'matrix', shape: [2, 2], data: [1, 0, 0, 1] },
    { type: 'tensor', shape: [2, 2, 2], data: [0, 1, 2, 3, 4, 5, 6, 7] },
    { type: 'graph', fields: { nodes: { type: 'array', items: [{ type: 'record', fields: { id: { type: 'string', value: 'n1' } } }] }, edges: { type: 'array', items: [] }, metadata: { type: 'string', value: 'graph' } } },
    { type: 'custom', schema: 'crisp.test.Sample', fields: { id: { type: 'uint64', value: 42n }, payload: { type: 'bytes', value: new Uint8Array([7, 8]) } } },
  ];
  for (const value of values) {
    const writer = new BinaryWriter();
    writeValue(writer, value);
    const decoded = readValue(new BinaryReader(writer.finish()));
    assert.deepEqual(decoded, value, `binary round-trip mismatch for ${value.type}`);
    const fromJson = ui.fromPlain(ui.toPlain(value));
    assert.deepEqual(normalize(fromJson), normalize(value), `JSON editor round-trip mismatch for ${value.type}`);
  }
  const clientModule = await import(pathToFileURL(join(scratch, 'client.mjs')).href);
  const client = new clientModule.CrispClient();
  client.request = async (kind, payload) => {
    assert.equal(kind, Kind.ListCustomMethods);
    const request = new BinaryReader(payload);
    assert.equal(request.string16(), 'crisp.example.Motor.v1');
    assert.equal(request.done(), true);
    return new BinaryReader(new BinaryWriter().u32(2)
      .string16('crisp.example.Motor.v1').string16('accelerate').string16('Increase RPM')
      .string16('crisp.example.Motor.v1').string16('stop').string16('Stop motor').finish());
  };
  const methodCatalog = await client.listCustomMethods('crisp.example.Motor.v1');
  assert.deepEqual(methodCatalog.map((method) => method.name), ['accelerate', 'stop']);

  const customObject = {
    handle: 77n, revision: 5n, label: 'motor',
    value: { type: 'custom', schema: 'crisp.example.Motor.v1', fields: {
      rpm: { type: 'float64', value: 500 }, running: { type: 'boolean', value: true },
    } },
  };
  client.request = async (kind, payload) => {
    assert.equal(kind, Kind.InvokeCustomMethod);
    const request = new BinaryReader(payload);
    assert.equal(request.u64(), 77n);
    assert.equal(request.u64(), 5n);
    request.u64(); // generated transaction id
    assert.equal(request.string16(), 'accelerate');
    assert.deepEqual(readValue(request), { type: 'array', items: [{ type: 'float64', value: 25 }] });
    assert.equal(request.done(), true);
    const response = new BinaryWriter().u64(77n).u64(6n).u8(0)
      .u64(77n).u64(6n).string16('motor');
    writeValue(response, { type: 'custom', schema: 'crisp.example.Motor.v1', fields: {
      rpm: { type: 'float64', value: 525 }, running: { type: 'boolean', value: true },
    } });
    return new BinaryReader(response.finish());
  };
  const invoked = await client.invokeCustomMethod(customObject, 'accelerate', {
    type: 'array', items: [{ type: 'float64', value: 25 }],
  });
  assert.equal(invoked.mutation.sequence, 6n);
  assert.equal(invoked.object.value.fields.rpm.value, 525);

  client.request = async (kind, payload) => {
    assert.equal(kind, Kind.DescribeCustomSchema);
    const request = new BinaryReader(payload); assert.equal(request.string16(), 'crisp.example.Motor.v1');
    const response = new BinaryWriter().u32(2)
      .string16('crisp.example.Motor.v1').string16('get_rpm').string16('rpm').string16('Read RPM').u8(0).u8(0).u8(0).string16('float64')
      .string16('crisp.example.Motor.v1').string16('stop').string16('stop').string16('Stop motor').u8(1).u8(0).u8(0).string16('null')
      .u32(1).string16('crisp.example.Motor.v1').string16('motor_create').string16('Create motor').u8(2).string16('string').string16('float64')
      .u8(1).string16('crisp.example.Motor.v1').u32(3).string16('Motor schema').string16('')
      .u16(2).string16('name').string16('string').u8(0).string16('rpm').string16('float64').u8(1)
      .u16(1).string16('crisp.example.Motor.v2');
    return new BinaryReader(response.finish());
  };
  const descriptor = await client.describeCustomSchema('crisp.example.Motor.v1');
  assert.equal(descriptor.methods[0].id, 'get_rpm');
  assert.equal(descriptor.methods[0].mutates, false);
  assert.equal(descriptor.constructors[0].id, 'motor_create');
  assert.equal(descriptor.type.baseSchema, '');
  assert.equal(descriptor.type.fields[0].writable, false);
  assert.deepEqual(descriptor.migrationTargets, ['crisp.example.Motor.v2']);

  client.request = async (kind, payload) => {
    assert.equal(kind, Kind.ConstructCustom);
    const request = new BinaryReader(payload); request.u64();
    assert.equal(request.string16(), 'motor-new');
    assert.equal(request.string16(), 'crisp.example.Motor.v1');
    assert.equal(request.string16(), 'motor_create');
    assert.deepEqual(readValue(request), { type: 'array', items: [{ type: 'string', value: 'motor-new' }, { type: 'float64', value: 10 }] });
    return new BinaryReader(new BinaryWriter().u64(88n).u64(10n).u8(0).finish());
  };
  const created = await client.constructCustomObject('motor-new', 'crisp.example.Motor.v1', 'motor_create', {
    type: 'array', items: [{ type: 'string', value: 'motor-new' }, { type: 'float64', value: 10 }],
  });
  assert.equal(created.handle, 88n);

  client.request = async (kind, payload) => {
    assert.equal(kind, Kind.MigrateCustom);
    const request = new BinaryReader(payload); assert.equal(request.u64(), 77n); assert.equal(request.u64(), 5n);
    request.u64(); assert.equal(request.string16(), 'crisp.example.Motor.v2'); assert.equal(request.done(), true);
    return new BinaryReader(new BinaryWriter().u64(77n).u64(9n).u8(0).finish());
  };
  const migrated = await client.migrateCustomObject(customObject, 'crisp.example.Motor.v2');
  assert.equal(migrated.sequence, 9n);

  client.request = async (kind, payload) => {
    assert.equal(kind, Kind.InvokeCustomMethodV2);
    const request = new BinaryReader(payload); assert.equal(request.u64(), 77n); assert.equal(request.u64(), 5n);
    request.u64(); assert.equal(request.string16(), 'get_rpm');
    assert.deepEqual(readValue(request), { type: 'array', items: [] });
    const response = new BinaryWriter().u64(77n).u64(5n).u8(0).u64(77n).u64(5n).string16('motor');
    writeValue(response, customObject.value);
    writeValue(response, { type: 'float64', value: 500 });
    return new BinaryReader(response.finish());
  };
  const queried = await client.invokeCustomMethodV2(customObject, 'get_rpm', { type: 'array', items: [] });
  assert.equal(queried.result.type, 'float64');
  assert.equal(queried.result.value, 500);

  client.request = async (kind, payload) => {
    assert.equal(kind, Kind.InvokeCustomStatic);
    const request = new BinaryReader(payload); assert.equal(request.string16(), 'crisp.example.Motor.v1');
    assert.equal(request.string16(), 'clamp_target');
    assert.deepEqual(readValue(request), { type: 'array', items: [{ type: 'float64', value: 120 }] });
    const response = new BinaryWriter(); writeValue(response, { type: 'float64', value: 100 });
    return new BinaryReader(response.finish());
  };
  const staticResult = await client.invokeCustomStatic('crisp.example.Motor.v1', 'clamp_target', {
    type: 'array', items: [{ type: 'float64', value: 120 }],
  });
  assert.equal(staticResult.value, 100);
  const pagePayload = new BinaryWriter().u64(300n).u64(1n).u32(2)
    .u64(255n).u64(1001n).u8(1).u64(259n).u64(1002n).u8(2).finish();
  client.request = async () => new BinaryReader(pagePayload);
  const page = await client.typedChanges(0n, 2);
  assert.equal(page.latest, 300n);
  assert.equal(page.nextSequence, 259n, 'full tenant-filtered page must resume from its last returned event');
  client.request = async () => new BinaryReader(new BinaryWriter().u64(300n).u64(1n).u32(1)
    .u64(259n).u64(1002n).u8(2).finish());
  const finalPage = await client.typedChanges(259n, 2);
  assert.equal(finalPage.nextSequence, 300n, 'short page should advance to global latest sequence');

  const path = ui.parsePath('settings[0]["field.with.dot"]');
  assert.deepEqual(path, [
    { kind: 'key', key: 'settings' },
    { kind: 'index', index: 0 },
    { kind: 'key', key: 'field.with.dot' },
  ]);
  const encodedFrame = encodeFrame(Kind.ReadTyped, 123n, new Uint8Array([1, 2, 3]));
  encodedFrame[5] |= 0x80; // server response direction bit
  const frame = decodeFrame(encodedFrame, Kind.ReadTyped);
  assert.equal(frame.requestId, 123n);
  assert.deepEqual([...frame.payload], [1, 2, 3]);
  console.log('CRISP browser codec tests passed: 13 value families/markers, 64-bit bounds, custom schema metadata, factories, method return values, static calls, migration frames, quoted paths, CRC and TS/TSX syntax.');
} finally {
  await rm(scratch, { recursive: true, force: true });
}
