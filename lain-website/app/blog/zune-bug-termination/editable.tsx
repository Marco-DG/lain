'use client';

// The post is an ordered list of items (text.json): text items (title, h2, p, code, output) and fixed parts of the
// page (the table, the code, the graphs...), which the page renders.
//
// TEMPORARY, for writing the post: with `?edit=1` on the dev server (`npm run dev`), every text item
// becomes a text box that can be moved, deleted, turned into a heading or a paragraph, and new ones
// inserted; "Save" writes the list to text.json through /api/dev-edit/zune. In a production build
// NODE_ENV is "production", so edit mode never turns on and the route answers 404.
// Remove the edit mode and app/api/dev-edit/ before publishing.

import React, { createContext, useContext, useEffect, useRef, useState } from 'react';
import textData from './text.json';
import styles from './Post.module.css';
import { Prose } from './parts';

export type Item = { t: string; text?: string; name?: string; caption?: string };
const ORIGINAL = (textData as { items: Item[] }).items;
// `code` is a code block, `output` a compiler's output (wrapped, like the other outputs in the post)
const isText = (it: Item) => it.t === 'p' || it.t === 'h2' || it.t === 'code' || it.t === 'output';
const isMono = (t: string) => t === 'code' || t === 'output';

type Ctx = {
    editing: boolean; items: Item[]; fill: (t: string) => string;
    setItems: (f: (xs: Item[]) => Item[]) => void;
};
const EditCtx = createContext<Ctx>({ editing: false, items: ORIGINAL, fill: t => t, setItems: () => {} });

export function EditProvider({ children, fill }: { children: React.ReactNode; fill: (t: string) => string }) {
    const [editing, setEditing] = useState(false);
    const [items, setItemsState] = useState<Item[]>(ORIGINAL);
    const [saved, setSaved] = useState(JSON.stringify(ORIGINAL));
    const [status, setStatus] = useState('');
    useEffect(() => {
        setItemsState(ORIGINAL);
        setSaved(JSON.stringify(ORIGINAL));
    }, [ORIGINAL]);
    useEffect(() => {
        if (process.env.NODE_ENV === 'development' && new URLSearchParams(window.location.search).get('edit') === '1') {
            setEditing(true);
        }
    }, []);
    const dirty = JSON.stringify(items) !== saved;
    const save = async () => {
        setStatus('saving…');
        const r = await fetch('/api/dev-edit/zune', {
            method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ items }),
        });
        if (r.ok) { setSaved(JSON.stringify(items)); setStatus('saved, the previous text is backed up'); }
        else { setStatus(`NOT saved: ${r.status} ${await r.text()}`); }
    };
    return (
        <EditCtx.Provider value={{ editing, items, fill, setItems: f => setItemsState(f) }}>
            {children}
            {editing ? (
                <div className={styles.editBar}>
                    <span>Edit mode{dirty ? ' · unsaved changes' : ''}{status ? ` · ${status}` : ''}</span>
                    <button onClick={save} disabled={!dirty}>Save</button>
                    <button onClick={() => { setItemsState(JSON.parse(saved)); setStatus('changes discarded'); }} disabled={!dirty}>Discard</button>
                </div>
            ) : null}
        </EditCtx.Provider>
    );
}

function Box({ value, kind, onChange }: { value: string; kind: string; onChange: (v: string) => void }) {
    const ref = useRef<HTMLTextAreaElement>(null);
    useEffect(() => {
        const el = ref.current;
        if (el) { el.style.height = 'auto'; el.style.height = el.scrollHeight + 'px'; }
    }, [value]);
    return (
        <textarea ref={ref} className={`${styles.editBox} ${styles['edit_' + (isMono(kind) ? 'code' : kind)] || ''}`} value={value}
            onChange={e => onChange(e.target.value)} spellCheck={!isMono(kind)}
            placeholder={kind === 'h2' ? 'heading' : isMono(kind) ? kind : 'paragraph'} />
    );
}

export function Title() {
    const { editing, items, setItems } = useContext(EditCtx);
    const i = items.findIndex(x => x.t === 'title');
    if (i < 0) return null;
    if (editing) {
        return <Box value={items[i].text ?? ''} kind="h1"
            onChange={v => setItems(xs => xs.map((x, j) => (j === i ? { ...x, text: v } : x)))} />;
    }
    return <h1 className={styles.title}>{items[i].text}</h1>;
}

// Renders the list. `render` draws a fixed part; for a figure it is given the caption to show.
export function Blocks({ render }: { render: (it: Item, caption: React.ReactNode) => React.ReactNode }) {
    const { editing, items, setItems, fill } = useContext(EditCtx);
    const update = (i: number, patch: Partial<Item>) => setItems(xs => xs.map((x, j) => (j === i ? { ...x, ...patch } : x)));
    const insert = (i: number, t: string) => setItems(xs => [...xs.slice(0, i + 1), { t, text: '' }, ...xs.slice(i + 1)]);
    const remove = (i: number) => setItems(xs => xs.filter((_, j) => j !== i));
    const move = (i: number, d: number) => setItems(xs => {
        const j = i + d;
        if (j < 0 || j >= xs.length || xs[j].t === 'title') return xs;
        const c = [...xs]; [c[i], c[j]] = [c[j], c[i]]; return c;
    });

    return (
        <>
            {items.map((it, i) => {
                if (it.t === 'title') return null;
                let body: React.ReactNode;
                if (isText(it)) {
                    if (editing) {
                        body = (
                            <div className={styles.editItem}>
                                <Box value={it.text ?? ''} kind={it.t} onChange={v => update(i, { text: v })} />
                                <div className={styles.editTools}>
                                    <button onClick={() => move(i, -1)} title="move up">↑</button>
                                    <button onClick={() => move(i, 1)} title="move down">↓</button>
                                    {!isMono(it.t) ? (
                                        <button onClick={() => update(i, { t: it.t === 'p' ? 'h2' : 'p' })}>
                                            {it.t === 'p' ? 'make heading' : 'make paragraph'}
                                        </button>
                                    ) : null}
                                    <button onClick={() => remove(i)}>delete</button>
                                </div>
                            </div>
                        );
                    } else if (!(it.text ?? '').trim()) {
                        body = null;
                    } else {
                        body = it.t === 'h2' ? <h2>{it.text}</h2>
                            : it.t === 'code' ? <pre className={styles.code}>{it.text}</pre>
                            : it.t === 'output' ? <pre className={styles.output}>{it.text}</pre>
                            : <Prose>{fill(it.text ?? '')}</Prose>;
                    }
                } else {
                    const caption = it.t !== 'figure' ? null
                        : editing ? <Box value={it.caption ?? ''} kind="cap" onChange={v => update(i, { caption: v })} />
                        : fill(it.caption ?? '');
                    body = render(it, caption);
                }
                return (
                    <React.Fragment key={i}>
                        {body}
                        {editing ? (
                            <div className={styles.insertBar}>
                                <button onClick={() => insert(i, 'p')}>+ paragraph</button>
                                <button onClick={() => insert(i, 'h2')}>+ heading</button>
                                <button onClick={() => insert(i, 'code')}>+ code</button>
                            </div>
                        ) : null}
                    </React.Fragment>
                );
            })}
        </>
    );
}
