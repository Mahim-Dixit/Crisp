export const enum Kind {
  CreateNumeric = 1,
  SetNumber = 2,
  ReadObject = 3,
  DestroyObject = 4,
  ReadChanges = 5,
  ReadSnapshot = 6,
  CreateTyped = 7,
  ReadTyped = 8,
  MutateTyped = 9,
  DestroyTyped = 10,
  ReadTypedChanges = 11,
  ReadTypedSnapshot = 12,
  CompactTyped = 13,
  InvokeCustomMethod = 14,
  ListCustomMethods = 15,
  InvokeCustomMethodV2 = 16,
  InvokeCustomStatic = 17,
  ConstructCustom = 18,
  DescribeCustomSchema = 19,
  MigrateCustom = 20,
}

export const enum Status {
  Ok = 0,
  Invalid = 1,
  NotFound = 2,
  Conflict = 3,
  TransactionReuse = 4,
  Capacity = 5,
  ResyncRequired = 6,
  Unsupported = 7,
  Unauthorized = 8,
  Internal = 9,
}

export const enum Field {
  Value = 1,
  Minimum = 2,
  Maximum = 3,
}

export const enum ValueTag {
  Null = 0,
  Boolean = 1,
  Int64 = 2,
  UInt64 = 3,
  Float64 = 4,
  String = 5,
  Bytes = 6,
  Array = 7,
  Record = 8,
  Matrix = 9,
  Tensor = 10,
  Graph = 11,
  Custom = 12,
}

export type CrispValue =
  | { type: 'null' }
  | { type: 'boolean'; value: boolean }
  | { type: 'int64'; value: bigint }
  | { type: 'uint64'; value: bigint }
  | { type: 'float64'; value: number }
  | { type: 'string'; value: string }
  | { type: 'bytes'; value: Uint8Array }
  | { type: 'array'; items: CrispValue[] }
  | { type: 'record'; fields: Record<string, CrispValue> }
  | { type: 'matrix'; shape: number[]; data: number[] }
  | { type: 'tensor'; shape: number[]; data: number[] }
  | { type: 'graph'; fields: Record<string, CrispValue> }
  | { type: 'custom'; schema: string; fields: Record<string, CrispValue> };

export type PathSegment = { kind: 'key'; key: string } | { kind: 'index'; index: number };
export const enum PathMutation { Set = 1, Append = 2, Erase = 3 }

export interface Frame {
  kind: Kind;
  requestId: bigint;
  payload: Uint8Array;
}

export class BinaryWriter {
  private readonly parts: number[] = [];
  u8(value: number): this { this.parts.push(value & 0xff); return this; }
  u16(value: number): this { this.parts.push(value & 0xff, (value >>> 8) & 0xff); return this; }
  u32(value: number): this {
    this.parts.push(value & 0xff, (value >>> 8) & 0xff, (value >>> 16) & 0xff, (value >>> 24) & 0xff);
    return this;
  }
  u64(value: bigint): this {
    let v = BigInt.asUintN(64, value);
    for (let i = 0; i < 8; i += 1) { this.parts.push(Number(v & 0xffn)); v >>= 8n; }
    return this;
  }
  f64(value: number): this {
    if (!Number.isFinite(value)) throw new Error('CRISP does not accept non-finite numbers');
    const buffer = new ArrayBuffer(8);
    new DataView(buffer).setFloat64(0, value, true);
    return this.bytes(new Uint8Array(buffer));
  }
  bytes(value: Uint8Array): this { for (const byte of value) this.parts.push(byte); return this; }
  string16(value: string): this {
    const encoded = new TextEncoder().encode(value);
    if (encoded.length > 65535) throw new Error('CRISP string exceeds 65535 UTF-8 bytes');
    this.u16(encoded.length).bytes(encoded);
    return this;
  }
  string32(value: string): this {
    const encoded = new TextEncoder().encode(value);
    if (encoded.length > 65536) throw new Error('CRISP string exceeds 65536 UTF-8 bytes');
    this.u32(encoded.length).bytes(encoded);
    return this;
  }
  finish(): Uint8Array { return new Uint8Array(this.parts); }
  get length(): number { return this.parts.length; }
}

export class BinaryReader {
  private offset = 0;
  private readonly view: DataView;
  constructor(private readonly data: Uint8Array) {
    this.view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  }
  private require(size: number): void {
    if (!Number.isSafeInteger(size) || size < 0 || this.offset + size > this.data.length) {
      throw new Error('Truncated CRISP payload');
    }
  }
  u8(): number { this.require(1); return this.view.getUint8(this.offset++); }
  u16(): number { this.require(2); const v = this.view.getUint16(this.offset, true); this.offset += 2; return v; }
  u32(): number { this.require(4); const v = this.view.getUint32(this.offset, true); this.offset += 4; return v; }
  u64(): bigint { this.require(8); const v = this.view.getBigUint64(this.offset, true); this.offset += 8; return v; }
  f64(): number { this.require(8); const v = this.view.getFloat64(this.offset, true); this.offset += 8; if (!Number.isFinite(v)) throw new Error('Non-finite CRISP number'); return v; }
  bytes(size: number): Uint8Array { this.require(size); const value = this.data.subarray(this.offset, this.offset + size); this.offset += size; return value; }
  string16(maxBytes = 65535): string {
    const length = this.u16(); if (length > maxBytes) throw new Error('CRISP string exceeds configured limit');
    return new TextDecoder('utf-8', { fatal: true }).decode(this.bytes(length));
  }
  string32(maxBytes = 65536): string {
    const length = this.u32(); if (length > maxBytes) throw new Error('CRISP string exceeds configured limit');
    return new TextDecoder('utf-8', { fatal: true }).decode(this.bytes(length));
  }
  done(): boolean { return this.offset === this.data.length; }
  get remaining(): number { return this.data.length - this.offset; }
}

const MAX_DEPTH = 32;
const MAX_NODES = 100000;
const MAX_ITEMS = 65536;
function writeValueImpl(writer: BinaryWriter, value: CrispValue, depth: number, budget: { nodes: number }): void {
  if (depth > MAX_DEPTH || ++budget.nodes > MAX_NODES) throw new Error('CRISP value complexity limit exceeded');
  switch (value.type) {
    case 'null': writer.u8(ValueTag.Null); return;
    case 'boolean': writer.u8(ValueTag.Boolean).u8(value.value ? 1 : 0); return;
    case 'int64': writer.u8(ValueTag.Int64).u64(value.value); return;
    case 'uint64': writer.u8(ValueTag.UInt64).u64(value.value); return;
    case 'float64': writer.u8(ValueTag.Float64).f64(value.value); return;
    case 'string': writer.u8(ValueTag.String).string32(value.value); return;
    case 'bytes':
      if (value.value.length > 256 * 1024) throw new Error('CRISP binary value exceeds limit');
      writer.u8(ValueTag.Bytes).u32(value.value.length).bytes(value.value); return;
    case 'array':
      if (value.items.length > MAX_ITEMS) throw new Error('CRISP array exceeds item limit');
      writer.u8(ValueTag.Array).u32(value.items.length);
      for (const item of value.items) writeValueImpl(writer, item, depth + 1, budget);
      return;
    case 'record':
      writeRecord(writer, ValueTag.Record, value.fields, undefined, depth, budget); return;
    case 'custom':
      if (!value.schema || new TextEncoder().encode(value.schema).length > 128) throw new Error('Custom value requires a schema tag');
      writeRecord(writer, ValueTag.Custom, value.fields, value.schema, depth, budget); return;
    case 'graph':
      writeRecord(writer, ValueTag.Graph, value.fields, undefined, depth, budget); return;
    case 'matrix':
    case 'tensor': {
      const rank = value.shape.length;
      if (rank === 0 || rank > 16 || (value.type === 'matrix' && rank !== 2)) throw new Error('Invalid matrix/tensor rank');
      let product = 1;
      for (const dim of value.shape) {
        if (!Number.isInteger(dim) || dim <= 0 || product > 1_000_000 / dim) throw new Error('Invalid matrix/tensor dimensions');
        product *= dim;
      }
      if (product !== value.data.length || product > 1_000_000) throw new Error('Matrix/tensor shape mismatch');
      writer.u8(value.type === 'matrix' ? ValueTag.Matrix : ValueTag.Tensor).u8(rank);
      for (const dim of value.shape) writer.u32(dim);
      writer.u32(value.data.length);
      for (const number of value.data) writeValueImpl(writer, { type: 'float64', value: number }, depth + 1, budget);
      return;
    }
  }
}
function writeRecord(writer: BinaryWriter, tag: ValueTag, fields: Record<string, CrispValue>, schema: string | undefined,
                     depth: number, budget: { nodes: number }): void {
  const keys = Object.keys(fields).sort();
  if (keys.length > MAX_ITEMS) throw new Error('CRISP record exceeds field limit');
  writer.u8(tag);
  if (schema !== undefined) writer.string16(schema);
  writer.u32(keys.length);
  for (const key of keys) {
    if (!key || new TextEncoder().encode(key).length > 128) throw new Error('Invalid CRISP field name');
    writer.string16(key); writeValueImpl(writer, fields[key], depth + 1, budget);
  }
}
export function writeValue(writer: BinaryWriter, value: CrispValue): void {
  writeValueImpl(writer, value, 0, { nodes: 0 });
}

function readValueImpl(reader: BinaryReader, depth: number, budget: { nodes: number }): CrispValue {
  if (depth > MAX_DEPTH || ++budget.nodes > MAX_NODES) throw new Error('CRISP value complexity limit exceeded');
  const tag = reader.u8();
  switch (tag) {
    case ValueTag.Null: return { type: 'null' };
    case ValueTag.Boolean: { const b = reader.u8(); if (b > 1) throw new Error('Invalid boolean'); return { type: 'boolean', value: b === 1 }; }
    case ValueTag.Int64: return { type: 'int64', value: BigInt.asIntN(64, reader.u64()) };
    case ValueTag.UInt64: return { type: 'uint64', value: reader.u64() };
    case ValueTag.Float64: return { type: 'float64', value: reader.f64() };
    case ValueTag.String: return { type: 'string', value: reader.string32() };
    case ValueTag.Bytes: { const length = reader.u32(); if (length > 256 * 1024) throw new Error('CRISP binary exceeds limit'); return { type: 'bytes', value: reader.bytes(length).slice() }; }
    case ValueTag.Array: {
      const count = reader.u32(); if (count > MAX_ITEMS) throw new Error('CRISP array exceeds item limit');
      const items: CrispValue[] = []; for (let i = 0; i < count; i += 1) items.push(readValueImpl(reader, depth + 1, budget));
      return { type: 'array', items };
    }
    case ValueTag.Record:
    case ValueTag.Graph:
    case ValueTag.Custom: {
      const schema = tag === ValueTag.Custom ? reader.string16(128) : undefined;
      const count = reader.u32(); if (count > MAX_ITEMS) throw new Error('CRISP record exceeds field limit');
      const fields: Record<string, CrispValue> = {};
      for (let i = 0; i < count; i += 1) {
        const key = reader.string16(128); if (!key || Object.prototype.hasOwnProperty.call(fields, key)) throw new Error('Duplicate CRISP field');
        fields[key] = readValueImpl(reader, depth + 1, budget);
      }
      if (tag === ValueTag.Custom) return { type: 'custom', schema: schema || '', fields };
      if (tag === ValueTag.Graph) {
        const nodes = fields.nodes; const edges = fields.edges;
        if (!nodes || nodes.type !== 'array' || !edges || edges.type !== 'array') throw new Error('Invalid graph shape');
        return { type: 'graph', fields };
      }
      return { type: 'record', fields };
    }
    case ValueTag.Matrix:
    case ValueTag.Tensor: {
      const rank = reader.u8(); if (rank === 0 || rank > 16 || (tag === ValueTag.Matrix && rank !== 2)) throw new Error('Invalid matrix/tensor rank');
      const shape: number[] = []; let product = 1;
      for (let i = 0; i < rank; i += 1) { const dim = reader.u32(); if (dim === 0 || product > 1_000_000 / dim) throw new Error('Invalid matrix/tensor dimensions'); shape.push(dim); product *= dim; }
      const count = reader.u32(); if (count !== product || count > 1_000_000) throw new Error('Matrix/tensor shape mismatch');
      const data: number[] = [];
      for (let i = 0; i < count; i += 1) {
        const item = readValueImpl(reader, depth + 1, budget);
        if (item.type !== 'float64') throw new Error('Matrix/tensor elements must be Float64');
        data.push(item.value);
      }
      return tag === ValueTag.Matrix ? { type: 'matrix', shape, data } : { type: 'tensor', shape, data };
    }
    default: throw new Error(`Unknown CRISP value tag ${tag}`);
  }
}
export function readValue(reader: BinaryReader): CrispValue { return readValueImpl(reader, 0, { nodes: 0 }); }

export function writePath(writer: BinaryWriter, path: PathSegment[]): void {
  if (path.length > 32) throw new Error('CRISP path exceeds maximum depth');
  writer.u8(path.length);
  for (const segment of path) {
    if (segment.kind === 'key') { if (!segment.key || new TextEncoder().encode(segment.key).length > 128) throw new Error('Invalid path key'); writer.u8(0).string16(segment.key); }
    else writer.u8(1).u32(segment.index);
  }
}

const crcTable = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n += 1) { let c = n; for (let k = 0; k < 8; k += 1) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1); table[n] = c >>> 0; }
  return table;
})();
export function crc32(data: Uint8Array): number {
  let crc = 0xffffffff;
  for (const byte of data) crc = (crcTable[(crc ^ byte) & 0xff] ^ (crc >>> 8)) >>> 0;
  return (crc ^ 0xffffffff) >>> 0;
}
export function encodeFrame(kind: Kind, requestId: bigint, payload: Uint8Array): Uint8Array {
  if (payload.length > 1024 * 1024) throw new Error('CRISP payload exceeds 1 MiB');
  const out = new Uint8Array(24 + payload.length);
  out.set([0x43, 0x52, 0x53, 0x50], 0);
  const view = new DataView(out.buffer);
  view.setUint8(4, 1); view.setUint8(5, kind); view.setUint16(6, 0, true);
  view.setBigUint64(8, requestId, true); view.setUint32(16, payload.length, true); view.setUint32(20, crc32(payload), true);
  out.set(payload, 24); return out;
}
export function decodeFrame(data: Uint8Array, expectedKind: Kind): Frame {
  if (data.length < 24) throw new Error('Truncated CRISP response header');
  if (data[0] !== 0x43 || data[1] !== 0x52 || data[2] !== 0x53 || data[3] !== 0x50) throw new Error('Bad CRISP response magic');
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  if (view.getUint8(4) !== 1) throw new Error('Unsupported CRISP response version');
  if (view.getUint16(6, true) !== 0) throw new Error('Unsupported CRISP response flags');
  if (view.getUint8(5) !== (expectedKind | 0x80)) throw new Error('CRISP response kind mismatch');
  const length = view.getUint32(16, true);
  if (length > 1024 * 1024 || data.length !== 24 + length) throw new Error('CRISP response length mismatch');
  const payload = data.subarray(24);
  if (crc32(payload) !== view.getUint32(20, true)) throw new Error('CRISP response checksum mismatch');
  return { kind: expectedKind, requestId: view.getBigUint64(8, true), payload };
}
