import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import type { FormEvent } from 'react';
import { crisp, CrispError, CrispObject, fieldName, handleText } from './crisp/client';
import { Field, Status, PathMutation } from './crisp/protocol';
import type { CrispValue } from './crisp/protocol';
import type { CrispTypedObject, CrispCustomMethod, CrispConstructor, CrispCustomType } from './crisp/client';
import { makePreset, parsePath, parseJsonValue, toPlain } from './crisp/value-ui';
import type { ValuePreset } from './crisp/value-ui';

type ConnectionState = 'checking' | 'online' | 'offline';
type Activity = { id: number; at: string; message: string; tone: 'good' | 'warn' | 'bad' };

function formatTime(): string {
  return new Intl.DateTimeFormat(undefined, { hour: '2-digit', minute: '2-digit', second: '2-digit' }).format(new Date());
}

export default function App() {
  const [connection, setConnection] = useState<ConnectionState>('checking');
  const [objects, setObjects] = useState<CrispObject[]>([]);
  const [sequence, setSequence] = useState<bigint>(0n);
  const [label, setLabel] = useState('New numeric object');
  const [initialValue, setInitialValue] = useState('25');
  const [minimum, setMinimum] = useState('0');
  const [maximum, setMaximum] = useState('100');
  const [drafts, setDrafts] = useState<Record<string, { value: string; baseStamp: bigint }>>({});
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');
  const [activity, setActivity] = useState<Activity[]>([]);
  const [typedObjects, setTypedObjects] = useState<CrispTypedObject[]>([]);
  const [typedSequence, setTypedSequence] = useState<bigint>(0n);
  const [typedLabel, setTypedLabel] = useState('New typed object');
  const [typedPreset, setTypedPreset] = useState<ValuePreset>('record');
  const [selectedTypedHandle, setSelectedTypedHandle] = useState<string>('');
  const [typedPath, setTypedPath] = useState('name');
  const [typedInput, setTypedInput] = useState('\"edited from React\"');
  const [typedOperation, setTypedOperation] = useState<'set' | 'append' | 'erase'>('set');
  const [typedBaseRevision, setTypedBaseRevision] = useState<bigint | null>(null);
  const [typedBusy, setTypedBusy] = useState(false);
  const [customMethods, setCustomMethods] = useState<CrispCustomMethod[]>([]);
  const [customConstructors, setCustomConstructors] = useState<CrispConstructor[]>([]);
  const [customTypeDescriptor, setCustomTypeDescriptor] = useState<CrispCustomType | null>(null);
  const [customMethodName, setCustomMethodName] = useState('');
  const [customMethodArgs, setCustomMethodArgs] = useState('[250]');
  const [customMethodResult, setCustomMethodResult] = useState<CrispValue | null>(null);
  const [customConstructorId, setCustomConstructorId] = useState('');
  const [customConstructorArgs, setCustomConstructorArgs] = useState('[]');
  const [customMigrationTarget, setCustomMigrationTarget] = useState('');
  const [customMigrationTargets, setCustomMigrationTargets] = useState<string[]>([]);
  const sequenceRef = useRef(0n);
  const typedSequenceRef = useRef(0n);
  const activityId = useRef(0);

  const addActivity = useCallback((message: string, tone: Activity['tone'] = 'good') => {
    activityId.current += 1;
    setActivity((items) => [{ id: activityId.current, at: formatTime(), message, tone }, ...items].slice(0, 8));
  }, []);

  const replaceObject = useCallback((next: CrispObject) => {
    setObjects((current) => {
      const found = current.some((item) => item.handle === next.handle);
      if (!found) return [...current, next];
      // A delayed read response must never roll a projection back behind a newer commit.
      return current.map((item) => item.handle === next.handle
        ? (next.changeStamp >= item.changeStamp ? next : item)
        : item);
    });
  }, []);

  const removeObject = useCallback((handle: bigint) => {
    setObjects((current) => current.filter((item) => item.handle !== handle));
  }, []);

  const replaceTypedObject = useCallback((next: CrispTypedObject) => {
    setTypedObjects((current) => {
      const found = current.some((item) => item.handle === next.handle);
      if (!found) return [...current, next];
      return current.map((item) => item.handle === next.handle
        ? (next.revision >= item.revision ? next : item)
        : item);
    });
  }, []);

  const removeTypedObject = useCallback((handle: bigint) => {
    setTypedObjects((current) => current.filter((item) => item.handle !== handle));
    setSelectedTypedHandle((current) => current === handle.toString() ? '' : current);
    setTypedBaseRevision(null);
  }, []);

  const reloadTypedSnapshot = useCallback(async () => {
    let cursor = 0;
    let baseSequence = 0xffffffffffffffffn;
    const gathered: CrispTypedObject[] = [];
    for (let page = 0; page < 500; page += 1) {
      const result = await crisp.typedSnapshot(cursor, 32, baseSequence);
      if (page === 0) baseSequence = result.snapshotSequence;
      gathered.push(...result.objects);
      if (result.nextCursor === 0xffffffff) break;
      cursor = result.nextCursor;
      if (page === 499) throw new Error('Typed snapshot exceeds the safety page limit');
    }
    setTypedObjects(gathered);
    if (gathered.length > 0) setSelectedTypedHandle((current) => current || gathered[0].handle.toString());
    typedSequenceRef.current = baseSequence;
    setTypedSequence(baseSequence);
    addActivity(`Typed snapshot loaded: ${gathered.length} object(s)`, 'good');
  }, [addActivity]);

  const reloadSnapshot = useCallback(async () => {
    let cursor = 0;
    let baseSequence = 0xffffffffffffffffn;
    const gathered: CrispObject[] = [];
    for (let page = 0; page < 100; page += 1) {
      const result = await crisp.snapshot(cursor, 250, baseSequence);
      if (page === 0) baseSequence = result.snapshotSequence;
      gathered.push(...result.objects);
      if (result.nextCursor === 0xffffffff) break;
      cursor = result.nextCursor;
      if (page === 99) throw new Error('Snapshot exceeds the safety page limit');
    }
    setObjects(gathered);
    sequenceRef.current = baseSequence;
    setSequence(baseSequence);
    addActivity(`Snapshot loaded: ${gathered.length} object(s)`, 'good');
  }, [addActivity]);

  useEffect(() => {
    const controller = new AbortController();
    void (async () => {
      try {
        const ok = await crisp.health(controller.signal);
        if (!ok) throw new Error('Health endpoint unavailable');
        setConnection('online');
        await reloadSnapshot();
        await reloadTypedSnapshot();
      } catch (reason) {
        if (!controller.signal.aborted) {
          setConnection('offline');
          setError(reason instanceof Error ? reason.message : 'Unable to connect to CRISP');
        }
      }
    })();
    return () => controller.abort();
  }, [reloadSnapshot, reloadTypedSnapshot]);

  useEffect(() => {
    if (connection !== 'offline') return;
    let cancelled = false;
    let timer: number | undefined;
    const retry = async () => {
      try {
        const ok = await crisp.health();
        if (ok) {
          await reloadSnapshot();
          await reloadTypedSnapshot();
          if (!cancelled) { setError(''); setConnection('online'); }
          return;
        }
      } catch { /* keep retrying with bounded cadence */ }
      if (!cancelled) timer = window.setTimeout(retry, 3000);
    };
    timer = window.setTimeout(retry, 3000);
    return () => { cancelled = true; if (timer !== undefined) window.clearTimeout(timer); };
  }, [connection, reloadSnapshot, reloadTypedSnapshot]);

  useEffect(() => {
    if (connection !== 'online') return;
    let cancelled = false;
    let timer: number | undefined;
    const poll = async () => {
      try {
        const result = await crisp.changes(sequenceRef.current, 256);
        if (cancelled) return;
        if (result.changes.length > 0) {
          for (const change of result.changes) {
            if (change.operation === 3) {
              removeObject(change.handle);
              addActivity(`Object removed · ${handleText(change.handle)}`, 'warn');
            } else {
              try {
                const object = await crisp.read(change.handle);
                if (cancelled) return;
                replaceObject(object);
              } catch (reason) {
                if (reason instanceof CrispError && reason.status === Status.NotFound) removeObject(change.handle);
                else throw reason;
              }
            }
            sequenceRef.current = change.sequence;
          }
          setSequence(sequenceRef.current);
        }
        setConnection('online');
      } catch (reason) {
        if (cancelled) return;
        if (reason instanceof CrispError && reason.status === Status.ResyncRequired) {
          try { await reloadSnapshot(); } catch { setConnection('offline'); }
        } else {
          setConnection('offline');
          setError(reason instanceof Error ? reason.message : 'Change retrieval failed');
        }
      } finally {
        if (!cancelled) timer = window.setTimeout(poll, 1200);
      }
    };
    timer = window.setTimeout(poll, 900);
    return () => { cancelled = true; if (timer !== undefined) window.clearTimeout(timer); };
  }, [connection, addActivity, removeObject, replaceObject, reloadSnapshot]);

  useEffect(() => {
    if (connection !== 'online') return;
    let cancelled = false;
    let timer: number | undefined;
    const pollTyped = async () => {
      try {
        const result = await crisp.typedChanges(typedSequenceRef.current, 256);
        if (cancelled) return;
        for (const change of result.changes) {
          if (change.operation === 3) {
            removeTypedObject(change.handle);
            addActivity(`Typed object removed · ${handleText(change.handle)}`, 'warn');
          } else {
            try {
              const object = await crisp.readValue(change.handle);
              if (cancelled) return;
              replaceTypedObject(object);
            } catch (reason) {
              if (reason instanceof CrispError && reason.status === Status.NotFound) removeTypedObject(change.handle);
              else throw reason;
            }
          }
        }
        typedSequenceRef.current = result.nextSequence;
        setTypedSequence(result.nextSequence);
      } catch (reason) {
        if (cancelled) return;
        if (reason instanceof CrispError && reason.status === Status.ResyncRequired) {
          try { await reloadTypedSnapshot(); }
          catch { setConnection('offline'); setError('Typed data resynchronization failed'); }
        } else {
          setConnection('offline');
          setError(reason instanceof Error ? reason.message : 'Typed change retrieval failed');
        }
      } finally {
        if (!cancelled) timer = window.setTimeout(pollTyped, 1100);
      }
    };
    timer = window.setTimeout(pollTyped, 850);
    return () => { cancelled = true; if (timer !== undefined) window.clearTimeout(timer); };
  }, [connection, addActivity, removeTypedObject, replaceTypedObject, reloadTypedSnapshot]);

  const createObject = async (event: FormEvent) => {
    event.preventDefault();
    const value = Number(initialValue), min = Number(minimum), max = Number(maximum);
    if (![value, min, max].every(Number.isFinite) || min > max || value < min || value > max) {
      setError('Enter finite numbers with minimum ≤ value ≤ maximum.');
      return;
    }
    setBusy(true); setError('');
    try {
      const result = await crisp.createNumeric(value, min, max, label.trim() || 'Numeric object');
      const object = await crisp.read(result.handle);
      replaceObject(object);
      addActivity(`Created ${object.label} · ${handleText(object.handle)}`);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Creation failed');
    } finally { setBusy(false); }
  };

  const applyField = async (object: CrispObject, field: Field) => {
    const key = `${object.handle.toString()}:${field}`;
    const currentValue = field === Field.Value ? object.value : field === Field.Minimum ? object.minimum : object.maximum;
    const draft = drafts[key];
    const value = Number(draft?.value ?? String(currentValue));
    const expectedStamp = draft?.baseStamp ?? object.fieldStamps[field - 1];
    if (!Number.isFinite(value)) { setError(`${fieldName(field)} must be a finite number.`); return; }
    setBusy(true); setError('');
    try {
      const result = await crisp.setNumber(object, field, value, expectedStamp);
      const refreshed = await crisp.read(result.handle);
      replaceObject(refreshed);
      setDrafts((current) => { const next = { ...current }; delete next[key]; return next; });
      addActivity(`Updated ${fieldName(field)} for ${refreshed.label} · ${value}`);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Update failed');
      if (reason instanceof CrispError && reason.status === Status.Conflict) {
        // Discard the stale draft. The next edit starts from the refreshed field stamp.
        setDrafts((current) => { const next = { ...current }; delete next[key]; return next; });
        try { replaceObject(await crisp.read(object.handle)); } catch { /* object may have been deleted */ }
      }
    } finally { setBusy(false); }
  };

  const deleteObject = async (object: CrispObject) => {
    setBusy(true); setError('');
    try {
      const result = await crisp.destroy(object.handle);
      removeObject(object.handle);
      addActivity(`Destroyed ${object.label}`, 'warn');
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Delete failed');
    } finally { setBusy(false); }
  };

  const createTypedObject = async (event: FormEvent) => {
    event.preventDefault();
    setTypedBusy(true); setError('');
    try {
      const value = makePreset(typedPreset);
      const result = await crisp.createValue(typedLabel.trim() || `${typedPreset} object`, value);
      const object = await crisp.readValue(result.handle);
      replaceTypedObject(object);
      setSelectedTypedHandle(object.handle.toString());
      setTypedBaseRevision(null);
      addActivity(`Created typed ${object.value.type} · ${handleText(object.handle)}`);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Typed object creation failed');
    } finally { setTypedBusy(false); }
  };

  const selectedTypedObject = typedObjects.find((item) => item.handle.toString() === selectedTypedHandle);

  useEffect(() => {
    const value = selectedTypedObject?.value;
    if (!value || value.type !== 'custom') {
      setCustomMethods([]); setCustomConstructors([]); setCustomTypeDescriptor(null);
      setCustomMethodName(''); setCustomConstructorId(''); setCustomMethodResult(null); setCustomMigrationTarget(''); setCustomMigrationTargets([]);
      return;
    }
    let cancelled = false;
    void crisp.describeCustomSchema(value.schema).then((descriptor) => {
      if (cancelled) return;
      setCustomMethods(descriptor.methods);
      setCustomConstructors(descriptor.constructors);
      setCustomTypeDescriptor(descriptor.type);
      setCustomMethodName((current) => descriptor.methods.some((method) => method.id === current) ? current : (descriptor.methods[0]?.id ?? ''));
      setCustomConstructorId((current) => descriptor.constructors.some((ctor) => ctor.id === current) ? current : (descriptor.constructors[0]?.id ?? ''));
      setCustomMigrationTargets(descriptor.migrationTargets);
      setCustomMigrationTarget((current) => descriptor.migrationTargets.includes(current) ? current : (descriptor.migrationTargets[0] ?? ''));
      setCustomMethodResult(null);
    }).catch((reason) => { if (!cancelled) setError(reason instanceof Error ? reason.message : 'Could not load custom schema'); });
    return () => { cancelled = true; };
  }, [selectedTypedObject?.handle, selectedTypedObject?.value.type,
      selectedTypedObject?.value.type === 'custom' ? selectedTypedObject.value.schema : '']);

  const invokeCustomMethod = async () => {
    if (!selectedTypedObject || !customMethodName) return;
    const descriptor = customMethods.find((method) => method.id === customMethodName);
    if (!descriptor) return;
    setTypedBusy(true); setError(''); setCustomMethodResult(null);
    try {
      const args = parseJsonValue(customMethodArgs);
      if (descriptor.isStatic) {
        const result = await crisp.invokeCustomStatic(descriptor.schema, descriptor.id, args);
        setCustomMethodResult(result);
        addActivity(`Executed static ${descriptor.name} · returned ${descriptor.resultType}`);
      } else {
        const result = await crisp.invokeCustomMethodV2(selectedTypedObject, descriptor.id, args);
        replaceTypedObject(result.object);
        setTypedBaseRevision(null);
        setCustomMethodResult(result.result);
        addActivity(`Executed ${descriptor.name} · revision ${result.object.revision.toString()}`);
      }
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Custom method invocation failed');
      if (reason instanceof CrispError && reason.status === Status.Conflict) {
        setTypedBaseRevision(null);
        try { replaceTypedObject(await crisp.readValue(selectedTypedObject.handle)); } catch { /* object may have been deleted */ }
        addActivity('Custom method conflict · refreshed server version', 'warn');
      }
    } finally { setTypedBusy(false); }
  };

  const migrateCustomObject = async () => {
    if (!selectedTypedObject || !customMigrationTarget) return;
    setTypedBusy(true); setError('');
    try {
      await crisp.migrateCustomObject(selectedTypedObject, customMigrationTarget);
      const migrated = await crisp.readValue(selectedTypedObject.handle);
      replaceTypedObject(migrated);
      setTypedBaseRevision(null);
      addActivity(`Migrated ${selectedTypedObject.value.type === 'custom' ? selectedTypedObject.value.schema : 'object'} → ${customMigrationTarget}`);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Custom schema migration failed');
      if (reason instanceof CrispError && reason.status === Status.Conflict) {
        try { replaceTypedObject(await crisp.readValue(selectedTypedObject.handle)); } catch { /* deleted concurrently */ }
        addActivity('Schema migration conflict · refreshed server version', 'warn');
      }
    } finally { setTypedBusy(false); }
  };

  const constructCustomObject = async () => {
    if (!selectedTypedObject || !customTypeDescriptor || !customConstructorId) return;
    setTypedBusy(true); setError('');
    try {
      const args = parseJsonValue(customConstructorArgs);
      const label = `New ${customTypeDescriptor.schema.split('.').at(-1) ?? 'custom object'}`;
      const created = await crisp.constructCustomObject(label, customTypeDescriptor.schema, customConstructorId, args);
      const object = await crisp.readValue(created.handle);
      replaceTypedObject(object);
      setSelectedTypedHandle(object.handle.toString());
      setTypedBaseRevision(null);
      addActivity(`Constructed ${customTypeDescriptor.schema} · ${handleText(object.handle)}`);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Custom object construction failed');
    } finally { setTypedBusy(false); }
  };

  const applyTypedMutation = async () => {
    if (!selectedTypedObject) return;
    setTypedBusy(true); setError('');
    try {
      const path = parsePath(typedPath.trim());
      const operation = typedOperation === 'set' ? PathMutation.Set : typedOperation === 'append' ? PathMutation.Append : PathMutation.Erase;
      const replacement: CrispValue | undefined = operation === PathMutation.Erase ? undefined : parseJsonValue(typedInput);
      const baseRevision = typedBaseRevision ?? selectedTypedObject.revision;
      const result = await crisp.mutateValue(selectedTypedObject.handle, baseRevision, path, operation, replacement);
      const refreshed = await crisp.readValue(result.handle);
      replaceTypedObject(refreshed);
      setTypedBaseRevision(null);
      addActivity(`Updated typed object · revision ${refreshed.revision.toString()}`);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Typed mutation failed');
      if (reason instanceof CrispError && reason.status === Status.Conflict) {
        setTypedBaseRevision(null);
        try { replaceTypedObject(await crisp.readValue(selectedTypedObject.handle)); } catch { /* object may have been deleted */ }
        addActivity('Typed edit conflict · refreshed server version', 'warn');
      }
    } finally { setTypedBusy(false); }
  };

  const deleteTypedObject = async (object: CrispTypedObject) => {
    setTypedBusy(true); setError('');
    try {
      await crisp.destroyValue(object);
      removeTypedObject(object.handle);
      addActivity(`Deleted typed object · ${handleText(object.handle)}`, 'warn');
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : 'Typed delete failed');
      if (reason instanceof CrispError && reason.status === Status.Conflict) {
        try { replaceTypedObject(await crisp.readValue(object.handle)); } catch { /* already removed */ }
      }
    } finally { setTypedBusy(false); }
  };

  const sortedTypedObjects = useMemo(() => [...typedObjects].sort((a, b) => a.label.localeCompare(b.label)), [typedObjects]);
  const sortedObjects = useMemo(() => [...objects].sort((a, b) => a.label.localeCompare(b.label)), [objects]);

  return (
    <main className="app-shell">
      <header className="topbar">
        <a className="brand" href="#top" aria-label="CRISP home">
          <span className="brand-mark">C</span>
          <span><strong>CRISP</strong><small>CONTROL SURFACE</small></span>
        </a>
        <div className="top-meta">
          <span className={`connection ${connection}`}><i />{connection === 'online' ? 'ENGINE ONLINE' : connection === 'checking' ? 'CONNECTING' : 'ENGINE OFFLINE'}</span>
          <span className="protocol-tag">CRISP BINARY / V1</span>
        </div>
      </header>

      <section className="hero" id="top">
        <div>
          <p className="eyebrow">C++ OBJECT RUNTIME · REACT CLIENT</p>
          <h1>One authoritative<br /><em>object space.</em></h1>
          <p className="hero-copy">A shared control surface for the CRISP engine. React and native C++ applications edit the same C++-owned objects through validated operations.</p>
        </div>
        <div className="hero-stat">
          <span className="stat-label">COMMITTED CHANGE SEQUENCE</span>
          <strong>{sequence.toString()}</strong>
          <span className="stat-foot">Typed shared objects · no WebSocket</span>
        </div>
      </section>

      {error && <div className="error-banner" role="alert"><span>{error}</span><button onClick={() => setError('')} aria-label="Dismiss error">×</button></div>}

      <section className="workspace-grid">
        <section className="panel create-panel">
          <div className="panel-heading"><div><p className="eyebrow">OBJECT VAULT</p><h2>Create numeric object</h2></div><span className="panel-index">01</span></div>
          <form onSubmit={createObject} className="create-form">
            <label>Object label<input value={label} onChange={(e) => setLabel(e.target.value)} maxLength={128} placeholder="e.g. motor speed" /></label>
            <div className="input-row">
              <label>Initial value<input type="number" step="any" value={initialValue} onChange={(e) => setInitialValue(e.target.value)} required /></label>
              <label>Minimum<input type="number" step="any" value={minimum} onChange={(e) => setMinimum(e.target.value)} required /></label>
              <label>Maximum<input type="number" step="any" value={maximum} onChange={(e) => setMaximum(e.target.value)} required /></label>
            </div>
            <button className="primary-button" type="submit" disabled={busy || connection !== 'online'}><span>＋</span> Allocate object</button>
          </form>
          <div className="panel-note"><span className="note-dot" /> Validated allocation · generation-checked handle</div>
        </section>

        <section className="panel activity-panel">
          <div className="panel-heading"><div><p className="eyebrow">ENGINE ACTIVITY</p><h2>Recent operations</h2></div><span className="panel-index">02</span></div>
          <div className="activity-list">
            {activity.length === 0 ? <div className="empty-activity">Waiting for the first committed operation.</div> : activity.map((item) => (
              <div className="activity-item" key={item.id}><span className={`activity-marker ${item.tone}`} /><span className="activity-message">{item.message}</span><time>{item.at}</time></div>
            ))}
          </div>
          <div className="panel-note"><span className="note-dot blue" /> Change feed · HTTP retrieval</div>
        </section>
      </section>

      <section className="objects-section">
        <div className="section-heading"><div><p className="eyebrow">LIVE PROJECTIONS</p><h2>Managed objects <span>{objects.length.toString().padStart(2, '0')}</span></h2></div><div className="section-caption">React holds projections only<br />C++ applications use the same edit API</div></div>
        {sortedObjects.length === 0 ? (
          <div className="empty-state"><div className="empty-icon">◇</div><h3>No objects allocated</h3><p>Create a numeric object to see its C++-owned projection here.</p></div>
        ) : (
          <div className="object-grid">
            {sortedObjects.map((object) => {
              const key = object.handle.toString();
              return <article className="object-card" key={key}>
                <div className="object-card-top"><span className="object-type">NUMERIC / TYPE 01</span><button className="icon-button danger" onClick={() => void deleteObject(object)} disabled={busy} title="Destroy object" aria-label={`Destroy ${object.label}`}>×</button></div>
                <h3>{object.label || 'Numeric object'}</h3>
                <div className="value-line"><strong>{object.value.toLocaleString(undefined, { maximumFractionDigits: 6 })}</strong><span>VALUE</span></div>
                <div className="range-track"><span style={{ width: `${Math.max(0, Math.min(100, ((object.value - object.minimum) / (object.maximum - object.minimum || 1)) * 100))}%` }} /></div>
                <div className="range-labels"><span>MIN {object.minimum}</span><span>MAX {object.maximum}</span></div>
                <div className="field-editors">
                  {([
                    [Field.Value, 'Value', object.value],
                    [Field.Minimum, 'Minimum', object.minimum],
                    [Field.Maximum, 'Maximum', object.maximum],
                  ] as const).map(([field, title, currentValue]) => {
                    const draftKey = `${key}:${field}`;
                    return <div className="field-editor" key={field}>
                      <label htmlFor={`edit-${key}-${field}`}>{title}</label>
                      <div className="edit-row">
                        <input id={`edit-${key}-${field}`} type="number" step="any" disabled={busy}
                          value={drafts[draftKey]?.value ?? String(currentValue)}
                          onChange={(e) => setDrafts((current) => ({
                            ...current,
                            [draftKey]: {
                              value: e.target.value,
                              baseStamp: current[draftKey]?.baseStamp ?? object.fieldStamps[field - 1],
                            },
                          }))}
                          aria-label={`New ${title.toLowerCase()} for ${object.label}`} />
                        <button onClick={() => void applyField(object, field)} disabled={busy}>Apply</button>
                      </div>
                    </div>;
                  })}
                </div>
                <div className="object-meta"><span>HANDLE <code>{handleText(object.handle)}</code></span><span>REV <b>{object.changeStamp.toString()}</b></span></div>
              </article>;
            })}
          </div>
        )}
      </section>

      <section className="typed-section">
        <div className="section-heading">
          <div><p className="eyebrow">GENERALIZED VALUE VAULT</p><h2>Typed data objects <span>{typedObjects.length.toString().padStart(2, '0')}</span></h2></div>
          <div className="section-caption">Recursive values · arrays · records · matrices<br />tensors · graphs · custom structures</div>
        </div>
        <div className="typed-create panel">
          <form onSubmit={createTypedObject} className="typed-create-form">
            <label>Object label<input value={typedLabel} onChange={(e) => setTypedLabel(e.target.value)} maxLength={128} /></label>
            <label>Data structure<select value={typedPreset} onChange={(e) => setTypedPreset(e.target.value as ValuePreset)}>
              <option value="record">Record / nested fields</option><option value="array">Array</option><option value="matrix">Matrix (2D)</option>
              <option value="tensor">Tensor (3D)</option><option value="graph">Graph (nodes + edges)</option><option value="custom">Custom schema record</option>
            </select></label>
            <button className="primary-button" type="submit" disabled={typedBusy || connection !== 'online'}>＋ Create typed object</button>
          </form>
          <div className="panel-note"><span className="note-dot" /> CRISP typed binary value model · server validates every node and shape</div>
        </div>
        {sortedTypedObjects.length === 0 ? (
          <div className="empty-state"><div className="empty-icon">◇</div><h3>No typed objects allocated</h3><p>Create a record, array, matrix, tensor, graph, or custom structure.</p></div>
        ) : (
          <div className="typed-workspace">
            <div className="typed-list panel">
              <div className="panel-heading"><div><p className="eyebrow">OBJECT INDEX</p><h2>Typed objects</h2></div><span className="panel-index">{sortedTypedObjects.length.toString().padStart(2, '0')}</span></div>
              {sortedTypedObjects.map((object) => (
                <button className={`typed-object-link ${selectedTypedHandle === object.handle.toString() ? 'selected' : ''}`} key={object.handle.toString()}
                  onClick={() => { setSelectedTypedHandle(object.handle.toString()); setTypedBaseRevision(null); }}>
                  <span><b>{object.label}</b><small>{object.value.type.toUpperCase()} · {handleText(object.handle)}</small></span>
                  <strong>r{object.revision.toString()}</strong>
                </button>
              ))}
            </div>
            {selectedTypedObject && (
              <div className="typed-detail panel">
                <div className="panel-heading"><div><p className="eyebrow">LIVE VALUE PROJECTION</p><h2>{selectedTypedObject.label}</h2></div><button className="icon-button danger" onClick={() => void deleteTypedObject(selectedTypedObject)} disabled={typedBusy} title="Delete typed object">×</button></div>
                <div className="typed-meta"><span>TYPE <b>{selectedTypedObject.value.type.toUpperCase()}</b></span><span>REVISION <b>{selectedTypedObject.revision.toString()}</b></span><span>HANDLE <code>{handleText(selectedTypedObject.handle)}</code></span></div>
                <pre className="typed-preview">{JSON.stringify(toPlain(selectedTypedObject.value), null, 2)}</pre>
                {selectedTypedObject.value.type === 'custom' && <div className="custom-method-panel">
                  <div className="typed-editor-heading"><p className="eyebrow">CUSTOM C++ TYPE DESCRIPTOR</p><span>{customMethods.length} callables · {customConstructors.length} constructors</span></div>
                  {customTypeDescriptor && <>
                    <p className="typed-help"><b>{customTypeDescriptor.schema}</b> · schema v{customTypeDescriptor.version}{customTypeDescriptor.baseSchema ? ` · derives from ${customTypeDescriptor.baseSchema}` : ''}<br />{customTypeDescriptor.description}</p>
                    {customTypeDescriptor.fields.length > 0 && <div className="typed-field-list">{customTypeDescriptor.fields.map((field) => <span key={field.name}><b>{field.name}</b><small>{field.type} · {field.writable ? 'writable' : 'read-only'}</small></span>)}</div>}
                  </>}
                  {customTypeDescriptor && customMigrationTarget && <div className="typed-edit-grid">
                    <div className="typed-editor-heading"><p className="eyebrow">REGISTERED SCHEMA MIGRATION</p></div>
                    <label>Target schema<select value={customMigrationTarget} onChange={(e) => setCustomMigrationTarget(e.target.value)}>
                      {customMigrationTargets.map((target) => <option key={target} value={target}>{target}</option>)}
                    </select></label>
                    <p className="typed-help">Migration is an explicit trusted C++ transformation. It runs against the current schema and commits only if the object revision is unchanged.</p>
                    <button className="secondary-button" onClick={() => void migrateCustomObject()} disabled={typedBusy || connection !== 'online'}>Upgrade object schema</button>
                  </div>}
                  {customConstructors.length > 0 && <div className="typed-edit-grid">
                    <div className="typed-editor-heading"><p className="eyebrow">SERVER-REGISTERED CONSTRUCTORS</p></div>
                    <label>Constructor<select value={customConstructorId} onChange={(e) => setCustomConstructorId(e.target.value)}>
                      {customConstructors.map((ctor) => <option key={ctor.id} value={ctor.id}>{ctor.id} ({ctor.argumentTypes.join(', ') || 'no arguments'})</option>)}
                    </select></label>
                    <label>Constructor arguments (JSON)<textarea rows={2} value={customConstructorArgs} onChange={(e) => setCustomConstructorArgs(e.target.value)} /></label>
                    <p className="typed-help">{customConstructors.find((ctor) => ctor.id === customConstructorId)?.description ?? 'Choose a registered constructor.'} Constructor code executes only in the trusted C++ server.</p>
                    <button className="secondary-button" onClick={() => void constructCustomObject()} disabled={typedBusy || connection !== 'online'}>Create another instance</button>
                  </div>}
                  <div className="typed-editor-heading"><p className="eyebrow">REGISTERED C++ METHODS / FUNCTIONS</p><span>{customMethods.length} available</span></div>
                  {customMethods.length > 0 ? <div className="typed-edit-grid">
                    <label>Registered callable<select value={customMethodName} onChange={(e) => { setCustomMethodName(e.target.value); setCustomMethodResult(null); }}>
                      {customMethods.map((method) => <option key={`${method.schema}.${method.id}`} value={method.id}>{method.name} · {method.id}{method.isStatic ? ' · static' : ''}</option>)}
                    </select></label>
                    <label>Arguments (JSON)<textarea rows={2} value={customMethodArgs} onChange={(e) => setCustomMethodArgs(e.target.value)} /></label>
                    <p className="typed-help">{customMethods.find((method) => method.id === customMethodName)?.description ?? 'Choose a registered operation.'}<br />Arguments: {customMethods.find((method) => method.id === customMethodName)?.argumentTypes.join(', ') || 'none'} · Returns: {customMethods.find((method) => method.id === customMethodName)?.resultType ?? 'unknown'} · {customMethods.find((method) => method.id === customMethodName)?.mutates ? 'mutates object state' : 'query/static operation'}.</p>
                    <button className="primary-button" onClick={() => void invokeCustomMethod()} disabled={typedBusy || connection !== 'online'}>Run C++ callable</button>
                    {customMethodResult && <><p className="eyebrow">CALL RESULT</p><pre className="typed-preview">{JSON.stringify(toPlain(customMethodResult), null, 2)}</pre></>}
                  </div> : <p className="typed-help">No executable methods are registered for this schema on the server.</p>}
                </div>}
                <div className="typed-editor-heading"><p className="eyebrow">BIDIRECTIONAL EDITOR</p><span>Draft base revision: {typedBaseRevision?.toString() ?? selectedTypedObject.revision.toString()}</span></div>
                <div className="typed-edit-grid">
                  <label>Path<input value={typedPath} onChange={(e) => { setTypedPath(e.target.value); setTypedBaseRevision((current) => current ?? selectedTypedObject.revision); }} placeholder="settings.speed or samples[0]" /></label>
                  <label>Operation<select value={typedOperation} onChange={(e) => { setTypedOperation(e.target.value as 'set' | 'append' | 'erase'); setTypedBaseRevision((current) => current ?? selectedTypedObject.revision); }}>
                    <option value="set">Set existing value</option><option value="append">Append to array</option><option value="erase">Erase field / array element</option>
                  </select></label>
                  {typedOperation !== 'erase' && <label className="typed-value-input">Value (JSON)<textarea rows={3} value={typedInput} onChange={(e) => { setTypedInput(e.target.value); setTypedBaseRevision((current) => current ?? selectedTypedObject.revision); }} placeholder='{"$type":"matrix","shape":[2,2],"data":[1,0,0,1]} or {"x":1}' /></label>}
                </div>
                <div className="typed-actions"><button className="primary-button" onClick={() => void applyTypedMutation()} disabled={typedBusy || connection !== 'online'}>Apply typed mutation</button><button className="secondary-button" onClick={() => { setTypedBaseRevision(null); setTypedPath('name'); setTypedInput('\"edited from React\"'); setTypedOperation('set'); }} disabled={typedBusy}>Reset draft</button></div>
                <p className="typed-help">Use dot paths, [index], or ["field.with.dots"]. JSON supports typed markers: $type=record, int64, uint64, bytes, matrix, tensor, graph, and custom ($schema). Set replaces a value, Append targets an array, and Erase removes a record field or ordinary array element. An empty path replaces the root.</p>
              </div>
            )}
          </div>
        )}
        <div className="typed-footer-meta">TYPED CHANGE SEQUENCE <b>{typedSequence.toString()}</b> · STRICT OBJECT-REVISION COMPARE-AND-SET</div>
      </section>

      <footer className="footer"><span>CRISP ENGINE <b>0.5.0</b></span><span>HTTP REQUEST / RESPONSE · CUSTOM BINARY ENVELOPE</span><span>BIDIRECTIONAL C++ / REACT DATA EDITING</span></footer>
    </main>
  );
}
