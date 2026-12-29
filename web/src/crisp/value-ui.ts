import type { CrispValue, PathSegment } from './protocol';

export type ValuePreset = 'record' | 'array' | 'matrix' | 'tensor' | 'graph' | 'custom' | 'motor' | 'geoPoint';

export function makePreset(preset: ValuePreset): CrispValue {
  switch (preset) {
    case 'motor':
      return { type: 'custom', schema: 'crisp.example.Motor.v1', fields: {
        name: { type: 'string', value: 'motor-01' },
        rpm: { type: 'float64', value: 500 },
        maximum_rpm: { type: 'float64', value: 3000 },
        running: { type: 'boolean', value: true },
      } };
    case 'geoPoint':
      return { type: 'custom', schema: 'crisp.example.GeoPoint.v1', fields: {
        x: { type: 'float64', value: 1 }, y: { type: 'float64', value: 2 }, z: { type: 'float64', value: 3 },
      } };
    case 'array':
      return { type: 'array', items: [{ type: 'float64', value: 1 }, { type: 'float64', value: 2 }, { type: 'float64', value: 3 }] };
    case 'matrix':
      return { type: 'matrix', shape: [2, 2], data: [1, 0, 0, 1] };
    case 'tensor':
      return { type: 'tensor', shape: [2, 2, 2], data: [0, 1, 2, 3, 4, 5, 6, 7] };
    case 'graph':
      return {
        type: 'graph',
        fields: {
          nodes: { type: 'array', items: [
            { type: 'record', fields: { id: { type: 'string', value: 'a' }, label: { type: 'string', value: 'Source' } } },
            { type: 'record', fields: { id: { type: 'string', value: 'b' }, label: { type: 'string', value: 'Sink' } } },
          ] },
          edges: { type: 'array', items: [{ type: 'record', fields: { from: { type: 'string', value: 'a' }, to: { type: 'string', value: 'b' }, weight: { type: 'float64', value: 1 } } }] },
        },
      };
    case 'custom':
      return {
        type: 'custom', schema: 'crisp.ui.Device',
        fields: {
          name: { type: 'string', value: 'motor-01' },
          active: { type: 'boolean', value: true },
          samples: { type: 'array', items: [{ type: 'float64', value: 2.5 }, { type: 'float64', value: 3.75 }] },
          limits: { type: 'record', fields: { minimum: { type: 'float64', value: 0 }, maximum: { type: 'float64', value: 100 } } },
        },
      };
    case 'record':
    default:
      return {
        type: 'record',
        fields: {
          name: { type: 'string', value: 'shared-record' },
          count: { type: 'int64', value: 3n },
          enabled: { type: 'boolean', value: true },
          tags: { type: 'array', items: [{ type: 'string', value: 'react' }, { type: 'string', value: 'cpp' }] },
          metadata: { type: 'record', fields: { owner: { type: 'string', value: 'crisp' } } },
        },
      };
  }
}

function asRecord(value: unknown, description: string): Record<string, unknown> {
  if (typeof value !== 'object' || value === null || Array.isArray(value)) throw new Error(`${description} must be an object`);
  return value as Record<string, unknown>;
}
function asFiniteNumberArray(value: unknown, description: string): number[] {
  if (!Array.isArray(value) || !value.every((item) => typeof item === 'number' && Number.isFinite(item))) {
    throw new Error(`${description} must be an array of finite numbers`);
  }
  return value as number[];
}
function asShape(value: unknown, description: string): number[] {
  const shape = asFiniteNumberArray(value, `${description} shape`);
  if (shape.length === 0 || shape.length > 16 || !shape.every((dim) => Number.isSafeInteger(dim) && dim > 0)) {
    throw new Error(`${description} shape must contain 1–16 positive integer dimensions`);
  }
  const count = shape.reduce((product, dim) => product * dim, 1);
  if (!Number.isSafeInteger(count) || count > 1_000_000) throw new Error(`${description} exceeds the element limit`);
  return shape;
}

export function fromPlain(value: unknown): CrispValue {
  if (value === null) return { type: 'null' };
  if (typeof value === 'boolean') return { type: 'boolean', value };
  if (typeof value === 'number') {
    if (!Number.isFinite(value)) throw new Error('Only finite numbers are allowed');
    return { type: 'float64', value };
  }
  if (typeof value === 'string') return { type: 'string', value };
  if (Array.isArray(value)) return { type: 'array', items: value.map(fromPlain) };
  if (typeof value === 'object') {
    const record = asRecord(value, 'CRISP value');
    const marker = record.$type;
    if (marker === 'int64' || marker === 'uint64') {
      if (typeof record.value !== 'string' && typeof record.value !== 'number') throw new Error(`${marker} value must be decimal text`);
      const text = String(record.value);
      if (!/^-?\d+$/.test(text) || (marker === 'uint64' && text.startsWith('-'))) throw new Error(`Invalid ${marker} decimal value`);
      const parsed = BigInt(text);
      const min = marker === 'int64' ? -(1n << 63n) : 0n;
      const max = marker === 'int64' ? (1n << 63n) - 1n : (1n << 64n) - 1n;
      if (parsed < min || parsed > max) throw new Error(`${marker} value is out of range`);
      return marker === 'int64' ? { type: 'int64', value: parsed } : { type: 'uint64', value: parsed };
    }
    if (marker === 'bytes') {
      if (!Array.isArray(record.data) || !record.data.every((item) => Number.isInteger(item) && item >= 0 && item <= 255)) {
        throw new Error('Bytes data must contain integers in [0,255]');
      }
      return { type: 'bytes', value: new Uint8Array(record.data as number[]) };
    }
    if (marker === 'matrix' || marker === 'tensor') {
      const shape = asShape(record.shape, marker);
      const data = asFiniteNumberArray(record.data, marker);
      if (marker === 'matrix' && shape.length !== 2) throw new Error('A matrix must have rank 2');
      if (shape.reduce((product, dim) => product * dim, 1) !== data.length) throw new Error(`${marker} shape does not match data length`);
      return marker === 'matrix' ? { type: 'matrix', shape, data } : { type: 'tensor', shape, data };
    }
    if (marker === 'custom') {
      if (typeof record.$schema !== 'string' || !record.$schema || new TextEncoder().encode(record.$schema).length > 128) throw new Error('Custom values require a schema name');
      const fields = asRecord(record.fields, 'Custom fields');
      const encoded: Record<string, CrispValue> = Object.create(null) as Record<string, CrispValue>;
      for (const [key, child] of Object.entries(fields)) encoded[key] = fromPlain(child);
      return { type: 'custom', schema: record.$schema, fields: encoded };
    }
    if (marker === 'graph') {
      const fields: Record<string, CrispValue> = Object.create(null) as Record<string, CrispValue>;
      for (const [key, child] of Object.entries(record)) if (key !== '$type') fields[key] = fromPlain(child);
      if (fields.nodes?.type !== 'array' || fields.edges?.type !== 'array') throw new Error('Graph values require nodes and edges arrays');
      return { type: 'graph', fields };
    }
    if (marker === 'record') {
      const fields = asRecord(record.fields, 'Record fields');
      const encoded: Record<string, CrispValue> = Object.create(null) as Record<string, CrispValue>;
      for (const [key, child] of Object.entries(fields)) encoded[key] = fromPlain(child);
      return { type: 'record', fields: encoded };
    }
    const fields: Record<string, CrispValue> = Object.create(null) as Record<string, CrispValue>;
    for (const [key, child] of Object.entries(record)) fields[key] = fromPlain(child);
    return { type: 'record', fields };
  }
  throw new Error('Unsupported JSON value');
}

export function toPlain(value: CrispValue): unknown {
  switch (value.type) {
    case 'null': return null;
    case 'boolean': case 'float64': case 'string': return value.value;
    case 'int64': return { $type: 'int64', value: value.value.toString() };
    case 'uint64': return { $type: 'uint64', value: value.value.toString() };
    case 'bytes': return { $type: 'bytes', data: Array.from(value.value) };
    case 'array': return value.items.map(toPlain);
    case 'record': {
      const fields: Record<string, unknown> = Object.create(null) as Record<string, unknown>;
      for (const [key, child] of Object.entries(value.fields)) fields[key] = toPlain(child);
      return { $type: 'record', fields };
    }
    case 'matrix': case 'tensor': return { $type: value.type, shape: value.shape, data: value.data };
    case 'graph': {
      const fields: Record<string, unknown> = Object.create(null) as Record<string, unknown>;
      for (const [key, child] of Object.entries(value.fields)) fields[key] = toPlain(child);
      return { $type: 'graph', ...fields };
    }
    case 'custom': {
      const fields: Record<string, unknown> = Object.create(null) as Record<string, unknown>;
      for (const [key, child] of Object.entries(value.fields)) fields[key] = toPlain(child);
      return { $type: 'custom', $schema: value.schema, fields };
    }
  }
}

export function parsePath(input: string): PathSegment[] {
  const path: PathSegment[] = [];
  let i = 0;
  while (i < input.length) {
    if (input[i] === '.' || /\s/.test(input[i] ?? '')) { i += 1; continue; }
    if (input[i] === '[') {
      const close = input.indexOf(']', i + 1);
      if (close < 0) throw new Error('Missing closing ] in path');
      const raw = input.slice(i + 1, close).trim();
      if (/^\d+$/.test(raw)) {
        const index = Number(raw);
        if (!Number.isSafeInteger(index) || index > 0xffffffff) throw new Error('Array index is outside the supported range');
        path.push({ kind: 'index', index });
      } else if (raw.startsWith('"')) {
        let key: unknown;
        try { key = JSON.parse(raw); } catch { throw new Error('Quoted path keys must be valid JSON strings'); }
        if (typeof key !== 'string' || !key.length) throw new Error('Path key cannot be empty');
        path.push({ kind: 'key', key });
      } else {
        throw new Error('Use [0] for an index or ["field.name"] for a quoted key');
      }
      i = close + 1;
      continue;
    }
    const start = i;
    while (i < input.length && input[i] !== '.' && input[i] !== '[' && input[i] !== ']') i += 1;
    const key = input.slice(start, i).trim();
    if (!key) throw new Error('Empty path segment');
    path.push({ kind: 'key', key });
  }
  if (path.length > 32) throw new Error('Path exceeds 32 segments');
  return path;
}

export function parseJsonValue(input: string): CrispValue {
  return fromPlain(JSON.parse(input) as unknown);
}
