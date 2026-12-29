import {
  BinaryReader, BinaryWriter, decodeFrame, encodeFrame, readValue, writeValue, writePath,
  Field, Kind, Status, PathMutation,
} from './protocol';
import type { CrispValue, PathSegment } from './protocol';

export interface CrispObject {
  handle: bigint;
  changeStamp: bigint;
  value: number;
  minimum: number;
  maximum: number;
  flags: number;
  fieldStamps: [bigint, bigint, bigint];
  label: string;
}
export interface MutationReply { handle: bigint; sequence: bigint; duplicate: boolean; }
export interface Change { sequence: bigint; handle: bigint; field: number; operation: number; }
export interface ChangeReply { latest: bigint; oldest: bigint; changes: Change[]; }
export interface SnapshotReply { snapshotSequence: bigint; nextCursor: number; objects: CrispObject[]; }
export interface CrispTypedObject { handle: bigint; revision: bigint; label: string; value: CrispValue; }
export interface CrispCustomMethod {
  schema: string; id: string; name: string; description: string;
  argumentTypes: string[]; resultType: string; mutates: boolean; isStatic: boolean;
}
export interface CrispConstructor { schema: string; id: string; description: string; argumentTypes: string[]; }
export interface CrispCustomField { name: string; type: string; writable: boolean; }
export interface CrispCustomType {
  schema: string; version: number; description: string; baseSchema: string; fields: CrispCustomField[];
}
export interface CustomSchemaDescriptor {
  methods: CrispCustomMethod[]; constructors: CrispConstructor[]; type: CrispCustomType | null;
  migrationTargets: string[];
}
export interface CustomMethodReply { mutation: MutationReply; object: CrispTypedObject; result: CrispValue; }
export interface TypedChange { sequence: bigint; handle: bigint; operation: number; }
export interface TypedChangesReply { latest: bigint; oldest: bigint; nextSequence: bigint; changes: TypedChange[]; }
export interface TypedSnapshotReply { snapshotSequence: bigint; nextCursor: number; objects: CrispTypedObject[]; }

const API_BASE = (import.meta.env.VITE_CRISP_API_URL || 'http://127.0.0.1:9080').replace(/\/$/, '');
const API_TOKEN = import.meta.env.VITE_CRISP_API_TOKEN || '';
function randomSeed(): bigint {
  const words = crypto.getRandomValues(new Uint32Array(2));
  const value = (BigInt(words[1]) << 32n) | BigInt(words[0]);
  return value === 0n ? 1n : value;
}
let requestCounter = randomSeed();
let transactionCounter = randomSeed();

function nextRequestId(): bigint { requestCounter += 1n; return requestCounter; }
function nextTransactionId(): bigint { transactionCounter += 1n; return transactionCounter; }

function statusName(status: Status): string {
  return ({
    [Status.Ok]: 'OK', [Status.Invalid]: 'Invalid operation', [Status.NotFound]: 'Object not found',
    [Status.Conflict]: 'Field changed by another operation; refresh and retry',
    [Status.TransactionReuse]: 'Transaction identifier reused with different content',
    [Status.Capacity]: 'Object capacity reached', [Status.ResyncRequired]: 'Change history gap; reload snapshot',
    [Status.Unsupported]: 'Unsupported operation', [Status.Unauthorized]: 'Unauthorized',
    [Status.Internal]: 'Internal engine error',
  } as Record<number, string>)[status] || `Unknown CRISP status ${status}`;
}

function readStatus(reader: BinaryReader): Status {
  const status = reader.u16() as Status;
  if (status !== Status.Ok) throw new CrispError(status, statusName(status));
  return status;
}

export class CrispError extends Error {
  constructor(public readonly status: Status | null, message: string) { super(message); this.name = 'CrispError'; }
}

function decodeObject(reader: BinaryReader): CrispObject {
  return {
    handle: reader.u64(), changeStamp: reader.u64(), value: reader.f64(),
    minimum: reader.f64(), maximum: reader.f64(), flags: reader.u32(),
    fieldStamps: [reader.u64(), reader.u64(), reader.u64()], label: reader.string16(128),
  };
}

function decodeTypedObject(reader: BinaryReader): CrispTypedObject {
  return { handle: reader.u64(), revision: reader.u64(), label: reader.string16(128), value: readValue(reader) };
}
function decodeMutation(reader: BinaryReader): MutationReply {
  return { handle: reader.u64(), sequence: reader.u64(), duplicate: reader.u8() !== 0 };
}

export class CrispClient {
  private async request(kind: Kind, payload: Uint8Array, signal?: AbortSignal): Promise<BinaryReader> {
    const requestId = nextRequestId();
    const headers: Record<string, string> = { 'Content-Type': 'application/vnd.crisp.v1' };
    if (API_TOKEN) headers.Authorization = `Bearer ${API_TOKEN}`;
    let response: Response;
    try {
      response = await fetch(`${API_BASE}/crisp/v1`, {
        method: 'POST', headers, body: encodeFrame(kind, requestId, payload),
        cache: 'no-store', credentials: 'omit', signal,
      });
    } catch (error) {
      if (error instanceof DOMException && error.name === 'AbortError') throw error;
      throw new CrispError(null, `Cannot reach CRISP at ${API_BASE}. Is the C++ server running?`);
    }
    if (!response.ok) {
      const message = response.status === 401 ? 'CRISP authentication failed' : `CRISP HTTP error ${response.status}`;
      throw new CrispError(response.status === 401 ? Status.Unauthorized : null, message);
    }
    const frame = decodeFrame(new Uint8Array(await response.arrayBuffer()), kind);
    if (frame.requestId !== requestId) throw new CrispError(null, 'CRISP request identifier mismatch');
    const reader = new BinaryReader(frame.payload);
    readStatus(reader);
    return reader;
  }

  async health(signal?: AbortSignal): Promise<boolean> {
    const headers: Record<string, string> = {};
    if (API_TOKEN) headers.Authorization = `Bearer ${API_TOKEN}`;
    const response = await fetch(`${API_BASE}/health`, { headers, cache: 'no-store', signal, credentials: 'omit' });
    return response.ok;
  }

  async createNumeric(value: number, minimum: number, maximum: number, label: string): Promise<MutationReply> {
    const payload = new BinaryWriter().u64(nextTransactionId()).f64(value).f64(minimum).f64(maximum).string16(label).finish();
    const r = await this.request(Kind.CreateNumeric, payload);
    return { handle: r.u64(), sequence: r.u64(), duplicate: r.u8() !== 0 };
  }

  async setNumber(object: CrispObject, field: Field, value: number, expectedFieldStamp = object.fieldStamps[field - 1]): Promise<MutationReply> {
    const payload = new BinaryWriter().u64(object.handle).u16(field)
      .u64(expectedFieldStamp).u64(nextTransactionId()).f64(value).finish();
    const r = await this.request(Kind.SetNumber, payload);
    return { handle: r.u64(), sequence: r.u64(), duplicate: r.u8() !== 0 };
  }

  async read(handle: bigint): Promise<CrispObject> {
    const payload = new BinaryWriter().u64(handle).finish();
    const r = await this.request(Kind.ReadObject, payload);
    return decodeObject(r);
  }

  async destroy(handle: bigint): Promise<MutationReply> {
    const payload = new BinaryWriter().u64(handle).u64(nextTransactionId()).finish();
    const r = await this.request(Kind.DestroyObject, payload);
    return { handle: r.u64(), sequence: r.u64(), duplicate: r.u8() !== 0 };
  }

  async changes(after: bigint, limit = 256, signal?: AbortSignal): Promise<ChangeReply> {
    const payload = new BinaryWriter().u64(after).u32(limit).finish();
    const r = await this.request(Kind.ReadChanges, payload, signal);
    const latest = r.u64();
    const oldest = r.u64();
    const count = r.u32();
    if (count > limit) throw new CrispError(null, 'CRISP returned too many change records');
    const changes: Change[] = [];
    for (let i = 0; i < count; i += 1) {
      changes.push({ sequence: r.u64(), handle: r.u64(), field: r.u16(), operation: r.u8() });
      r.u8(); // reserved
    }
    return { latest, oldest, changes };
  }

  async snapshot(cursor = 0, limit = 250, snapshotSequence = 0xffffffffffffffffn): Promise<SnapshotReply> {
    const payload = new BinaryWriter().u32(cursor).u32(limit).u64(snapshotSequence).finish();
    const r = await this.request(Kind.ReadSnapshot, payload);
    const snapshotSequenceOut = r.u64();
    const nextCursor = r.u32();
    const count = r.u32();
    if (count > limit) throw new CrispError(null, 'CRISP returned too many snapshot objects');
    const objects: CrispObject[] = [];
    for (let i = 0; i < count; i += 1) objects.push(decodeObject(r));
    return { snapshotSequence: snapshotSequenceOut, nextCursor, objects };
  }

  async createValue(label: string, value: CrispValue): Promise<MutationReply> {
    if (!label.trim() || new TextEncoder().encode(label).length > 128) throw new Error('Object label must contain 1-128 UTF-8 bytes');
    const writer = new BinaryWriter().u64(nextTransactionId()).string16(label);
    writeValue(writer, value);
    return decodeMutation(await this.request(Kind.CreateTyped, writer.finish()));
  }

  async readValue(handle: bigint): Promise<CrispTypedObject> {
    const r = await this.request(Kind.ReadTyped, new BinaryWriter().u64(handle).finish());
    return decodeTypedObject(r);
  }

  async mutateValue(handle: bigint, expectedRevision: bigint, path: PathSegment[], operation: PathMutation,
                    replacement?: CrispValue): Promise<MutationReply> {
    if ((operation === PathMutation.Set || operation === PathMutation.Append) && replacement === undefined)
      throw new Error('CRISP set/append requires a replacement value');
    const writer = new BinaryWriter().u64(handle).u64(expectedRevision).u64(nextTransactionId()).u8(operation);
    writePath(writer, path);
    if (replacement !== undefined) writeValue(writer, replacement);
    return decodeMutation(await this.request(Kind.MutateTyped, writer.finish()));
  }

  async listCustomMethods(schema = ''): Promise<CrispCustomMethod[]> {
    const r = await this.request(Kind.ListCustomMethods, new BinaryWriter().string16(schema).finish());
    const count = r.u32();
    if (count > 4096 || count > Math.floor(r.remaining / 6)) throw new CrispError(null, 'Invalid CRISP custom method catalogue');
    const methods: CrispCustomMethod[] = [];
    for (let i = 0; i < count; i += 1) {
      const schema = r.string16(160);
      const name = r.string16(160);
      methods.push({ schema, id: name, name, description: r.string16(512),
        argumentTypes: [], resultType: 'unknown', mutates: true, isStatic: false });
    }
    if (!r.done()) throw new CrispError(null, 'Trailing custom method catalogue data');
    return methods;
  }

  async describeCustomSchema(schema: string): Promise<CustomSchemaDescriptor> {
    if (!schema || new TextEncoder().encode(schema).length > 160) throw new Error('Invalid custom schema identifier');
    const r = await this.request(Kind.DescribeCustomSchema, new BinaryWriter().string16(schema).finish());
    const methodCount = r.u32();
    if (methodCount > 4096) throw new CrispError(null, 'CRISP schema method catalogue exceeds limit');
    const methods: CrispCustomMethod[] = [];
    for (let i = 0; i < methodCount; i += 1) {
      const methodSchema = r.string16(160); const id = r.string16(160);
      const name = r.string16(160); const description = r.string16(512);
      const mutates = r.u8(); const isStatic = r.u8();
      if (mutates > 1 || isStatic > 1) throw new CrispError(null, 'Invalid CRISP method flags');
      const argumentCount = r.u8();
      if (argumentCount > 32) throw new CrispError(null, 'CRISP method arity exceeds limit');
      const argumentTypes: string[] = [];
      for (let a = 0; a < argumentCount; a += 1) argumentTypes.push(r.string16(160));
      methods.push({ schema: methodSchema, id, name, description, argumentTypes,
        resultType: r.string16(160), mutates: mutates !== 0, isStatic: isStatic !== 0 });
    }
    const constructorCount = r.u32();
    if (constructorCount > 256) throw new CrispError(null, 'CRISP constructor catalogue exceeds limit');
    const constructors: CrispConstructor[] = [];
    for (let i = 0; i < constructorCount; i += 1) {
      const constructorSchema = r.string16(160); const id = r.string16(160);
      const description = r.string16(512); const argumentCount = r.u8();
      if (argumentCount > 32) throw new CrispError(null, 'CRISP constructor arity exceeds limit');
      const argumentTypes: string[] = [];
      for (let a = 0; a < argumentCount; a += 1) argumentTypes.push(r.string16(160));
      constructors.push({ schema: constructorSchema, id, description, argumentTypes });
    }
    const hasType = r.u8();
    if (hasType > 1) throw new CrispError(null, 'Invalid CRISP schema presence flag');
    let type: CrispCustomType | null = null;
    if (hasType !== 0) {
      const typeSchema = r.string16(160); const version = r.u32();
      const description = r.string16(512); const baseSchema = r.string16(160);
      const fieldCount = r.u16();
      if (fieldCount > 256) throw new CrispError(null, 'CRISP schema field count exceeds limit');
      const fields: CrispCustomField[] = [];
      for (let i = 0; i < fieldCount; i += 1) {
        const name = r.string16(160); const fieldType = r.string16(160); const writable = r.u8();
        if (writable > 1) throw new CrispError(null, 'Invalid CRISP field mutability flag');
        fields.push({ name, type: fieldType, writable: writable !== 0 });
      }
      type = { schema: typeSchema, version, description, baseSchema, fields };
    }
    const migrationCount = r.u16();
    if (migrationCount > 256) throw new CrispError(null, 'CRISP migration target count exceeds limit');
    const migrationTargets: string[] = [];
    for (let i = 0; i < migrationCount; i += 1) migrationTargets.push(r.string16(160));
    if (!r.done()) throw new CrispError(null, 'Trailing CRISP schema descriptor data');
    return { methods, constructors, type, migrationTargets };
  }

  async migrateCustomObject(object: CrispTypedObject, targetSchema: string): Promise<MutationReply> {
    const writer = new BinaryWriter().u64(object.handle).u64(object.revision).u64(nextTransactionId()).string16(targetSchema);
    return decodeMutation(await this.request(Kind.MigrateCustom, writer.finish()));
  }

  async constructCustomObject(label: string, schema: string, constructorId: string, argumentsValue: CrispValue): Promise<MutationReply> {
    if (!label.trim() || new TextEncoder().encode(label).length > 128) throw new Error('Object label must contain 1-128 UTF-8 bytes');
    const writer = new BinaryWriter().u64(nextTransactionId()).string16(label).string16(schema).string16(constructorId);
    writeValue(writer, argumentsValue);
    return decodeMutation(await this.request(Kind.ConstructCustom, writer.finish()));
  }

  async invokeCustomMethodV2(object: CrispTypedObject, methodId: string, argumentsValue: CrispValue): Promise<CustomMethodReply> {
    if (!methodId || new TextEncoder().encode(methodId).length > 160) throw new Error('Invalid custom method identifier');
    const writer = new BinaryWriter().u64(object.handle).u64(object.revision).u64(nextTransactionId()).string16(methodId);
    writeValue(writer, argumentsValue);
    const r = await this.request(Kind.InvokeCustomMethodV2, writer.finish());
    const mutation = decodeMutation(r);
    const updated = decodeTypedObject(r);
    const result = readValue(r);
    if (!r.done()) throw new CrispError(null, 'Trailing custom method response data');
    return { mutation, object: updated, result };
  }

  async invokeCustomStatic(schema: string, methodId: string, argumentsValue: CrispValue): Promise<CrispValue> {
    const writer = new BinaryWriter().string16(schema).string16(methodId);
    writeValue(writer, argumentsValue);
    const r = await this.request(Kind.InvokeCustomStatic, writer.finish());
    const result = readValue(r);
    if (!r.done()) throw new CrispError(null, 'Trailing static method response data');
    return result;
  }

  async invokeCustomMethod(object: CrispTypedObject, methodName: string, argumentsValue: CrispValue): Promise<CustomMethodReply> {
    if (!methodName || new TextEncoder().encode(methodName).length > 128) throw new Error('Invalid custom method name');
    const writer = new BinaryWriter().u64(object.handle).u64(object.revision).u64(nextTransactionId()).string16(methodName);
    writeValue(writer, argumentsValue);
    const r = await this.request(Kind.InvokeCustomMethod, writer.finish());
    const mutation = decodeMutation(r);
    const updated = decodeTypedObject(r);
    if (!r.done()) throw new CrispError(null, 'Trailing custom method response data');
    return { mutation, object: updated, result: { type: 'null' } };
  }

  async destroyValue(object: CrispTypedObject): Promise<MutationReply> {
    const payload = new BinaryWriter().u64(object.handle).u64(object.revision).u64(nextTransactionId()).finish();
    return decodeMutation(await this.request(Kind.DestroyTyped, payload));
  }

  async typedChanges(after: bigint, limit = 256, signal?: AbortSignal): Promise<TypedChangesReply> {
    const payload = new BinaryWriter().u64(after).u32(limit).finish();
    const r = await this.request(Kind.ReadTypedChanges, payload, signal);
    const latest = r.u64(); const oldest = r.u64(); const count = r.u32();
    if (count > limit || count > Math.floor(r.remaining / 17)) throw new CrispError(null, 'Invalid CRISP typed change count');
    const changes: TypedChange[] = [];
    for (let i = 0; i < count; i += 1) changes.push({ sequence: r.u64(), handle: r.u64(), operation: r.u8() });
    if (!r.done()) throw new CrispError(null, 'Trailing CRISP typed change data');
    const nextSequence = count === limit && count > 0 ? changes[changes.length - 1].sequence : latest;
    return { latest, oldest, nextSequence, changes };
  }

  async typedSnapshot(cursor = 0, limit = 32, snapshotSequence = 0xffffffffffffffffn): Promise<TypedSnapshotReply> {
    const payload = new BinaryWriter().u32(cursor).u32(limit).u64(snapshotSequence).finish();
    const r = await this.request(Kind.ReadTypedSnapshot, payload);
    const snapshotSequenceOut = r.u64(); const nextCursor = r.u32(); const count = r.u32();
    if (count > limit) throw new CrispError(null, 'CRISP returned too many typed snapshot objects');
    const objects: CrispTypedObject[] = [];
    for (let i = 0; i < count; i += 1) objects.push(decodeTypedObject(r));
    if (!r.done()) throw new CrispError(null, 'Trailing CRISP typed snapshot data');
    return { snapshotSequence: snapshotSequenceOut, nextCursor, objects };
  }

  async compactTypedStore(): Promise<boolean> {
    const r = await this.request(Kind.CompactTyped, new Uint8Array());
    const result = r.u8() !== 0;
    if (!r.done()) throw new CrispError(null, 'Trailing CRISP compaction response data');
    return result;
  }
}

export const crisp = new CrispClient();
export function handleText(handle: bigint): string { return `0x${handle.toString(16).padStart(16, '0')}`; }
export function fieldName(field: number): string {
  return field === Field.Value ? 'value' : field === Field.Minimum ? 'minimum' : field === Field.Maximum ? 'maximum' : 'object';
}
