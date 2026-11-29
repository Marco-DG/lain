'use client';

import React, { useState } from 'react';
import styles from './Post.module.css';
import { Prose } from './parts';

// The Zune loop's blocks, drawn so the termination check can be followed by eye.
//
// The blocks and edges are those of the debugger's control-flow graphs shown above the figure
// (0007 - The Zune Freeze/img/debugger/cfg_zune.dot and cfg_zune_fixed.dot: bb1, bb2, bb4, bb6,
// bb7, bb8, bb5, and bb9 in the fix); only the instructions are replaced by the source lines they
// come from. Nothing is coloured by hand. The colours are what the compiler's own check computes
// on these blocks, run here in the browser (vra_progress_on_every_path in src/analysis/vra.h):
//
//   seen[H] = false
//   seen[b] = AND over in-loop preds q of ( seen[q] OR prog[q] )
//   terminates iff every back-edge source q satisfies seen[q] OR prog[q]
//
// and, when it fails, the path walked back from the back edge through blocks reached with no
// progress, as the compiler does for the note under its E011.

type Node = { id: string; x: number; y: number; w: number; h: number; lines: string[]; prog?: boolean; dim?: boolean };
type Edge = { from: string; to: string; pts: [number, number][]; label?: string; lx?: number; ly?: number; anchor?: 'start' | 'end' };

const H = 'bb1';
const BACK: Edge = { from: 'bb5', to: 'bb1', pts: [[280, 420], [10, 420], [10, 34], [200, 34]] };

const NODES: Node[] = [
    { id: 'bb1', x: 300, y: 34, w: 200, h: 34, lines: ['while days > 365'] },
    { id: 'bb2', x: 300, y: 112, w: 200, h: 34, lines: ['is_leap_year(year)'] },
    { id: 'bb4', x: 190, y: 192, w: 150, h: 34, lines: ['days > 366'] },
    { id: 'bb6', x: 470, y: 200, w: 200, h: 52, lines: ['days = days - 365', 'year = year + 1'], prog: true },
    { id: 'bb7', x: 112, y: 278, w: 184, h: 52, lines: ['days = days - 366', 'year = year + 1'], prog: true },
    { id: 'bb8', x: 245, y: 356, w: 120, h: 30, lines: ['end of inner if'], dim: true },
    { id: 'bb5', x: 345, y: 420, w: 130, h: 30, lines: ['end of body'], dim: true },
];
const BREAK: Node = { id: 'bb9', x: 330, y: 280, w: 90, h: 30, lines: ['break'] };

const COMMON: Edge[] = [
    { from: 'bb1', to: 'bb2', pts: [[300, 51], [300, 95]], label: 'true', lx: 308, ly: 78, anchor: 'start' },
    { from: 'bb2', to: 'bb4', pts: [[250, 129], [205, 175]], label: 'leap year', lx: 220, ly: 150, anchor: 'end' },
    { from: 'bb2', to: 'bb6', pts: [[350, 129], [440, 174]], label: 'not a leap year', lx: 402, ly: 145, anchor: 'start' },
    { from: 'bb4', to: 'bb7', pts: [[150, 209], [125, 252]], label: 'true', lx: 126, ly: 234, anchor: 'end' },
    { from: 'bb7', to: 'bb8', pts: [[150, 304], [232, 341]] },
    { from: 'bb8', to: 'bb5', pts: [[275, 371], [320, 405]] },
    { from: 'bb6', to: 'bb5', pts: [[570, 200], [596, 200], [596, 420], [410, 420]] },
];
const ORIGINAL: Edge[] = [...COMMON,
    { from: 'bb4', to: 'bb8', pts: [[228, 209], [240, 341]], label: 'false', lx: 246, ly: 268, anchor: 'start' }];
const FIXED: Edge[] = [...COMMON,
    { from: 'bb4', to: 'bb9', pts: [[240, 209], [318, 265]], label: 'false', lx: 282, ly: 230, anchor: 'start' }];

const PROG = '#2dd4bf';
const BAD = '#f87171';
const PLAIN = '#8b919c';

// The compiler's check, on this graph: which blocks are reached with progress on every way in,
// whether the back edge is, and if not, the path back to the header that made it fail.
function check(edges: Edge[], prog: Set<string>) {
    const inLoop = new Set(edges.flatMap(e => [e.from, e.to]).concat([BACK.from]));
    const preds = (b: string) => [...edges, BACK].filter(e => e.to === b && inLoop.has(e.from)).map(e => e.from);
    const seen: Record<string, boolean> = {};
    inLoop.forEach(b => { seen[b] = b !== H; });
    for (let changed = true; changed;) {
        changed = false;
        inLoop.forEach(b => {
            if (b === H) return;
            const v = preds(b).every(q => seen[q] || prog.has(q));
            if (v !== seen[b]) { seen[b] = v; changed = true; }
        });
    }
    const ok = seen[BACK.from] || prog.has(BACK.from);
    const bad = new Set<string>();                 // edges "from>to" on the failing path
    if (!ok) {
        bad.add(`${BACK.from}>${BACK.to}`);
        let b = BACK.from;
        const visited = new Set<string>();
        while (b !== H && !visited.has(b)) {
            visited.add(b);
            const p = edges.find(e => e.to === b && !(seen[e.from] || prog.has(e.from)));
            if (!p) break;
            bad.add(`${p.from}>${p.to}`);
            b = p.from;
        }
    }
    return { ok, bad };
}

function Arrow({ e, color, marker }: { e: Edge; color: string; marker: string }) {
    const d = e.pts.map(([x, y], i) => `${i ? 'L' : 'M'}${x},${y}`).join(' ');
    return (
        <g>
            <path d={d} fill="none" style={{ stroke: color }} strokeWidth={color === PLAIN ? 1.4 : 2.2} markerEnd={`url(#${marker})`} />
            {e.label ? <text x={e.lx} y={e.ly} textAnchor={e.anchor} className={styles.pathsLabel}>{e.label}</text> : null}
        </g>
    );
}

function Box({ n, color }: { n: Node; color: string }) {
    const top = n.y - n.h / 2;
    return (
        <g>
            <rect x={n.x - n.w / 2} y={top} width={n.w} height={n.h} rx={5}
                style={{ fill: 'var(--bg-secondary)', stroke: color }} strokeWidth={n.prog ? 2 : 1.3} />
            <text x={n.x - n.w / 2} y={top - 5} className={styles.pathsId}>{n.id}</text>
            {n.lines.map((l, i) => (
                <text key={i} x={n.x} y={n.y + 5 + (i - (n.lines.length - 1) / 2) * 18} textAnchor="middle"
                    className={n.dim ? styles.pathsDim : styles.pathsCode}>{l}</text>
            ))}
            {n.prog ? <text x={n.x + n.w / 2} y={top - 5} textAnchor="end" className={styles.pathsTag} style={{ fill: PROG }}>days falls</text> : null}
        </g>
    );
}

const NOTES = {
    original: 'On the last day of a leap year `days` is 366. The path bb2, bb4 (false), bb8, bb5 gets back to the loop test without passing a block where `days` falls, so Lain refuses the loop.',
    fixed: 'With the fix, the false branch of bb4 is the `break` in bb9, which leaves the loop. Every way back to bb1 now passes bb6 or bb7, where `days` falls, so the loop ends.',
};

export function ZunePaths() {
    const [mode, setMode] = useState<'original' | 'fixed'>('original');
    const edges = mode === 'original' ? ORIGINAL : FIXED;
    const nodes = mode === 'original' ? NODES : [...NODES, BREAK];
    const prog = new Set(nodes.filter(n => n.prog).map(n => n.id));
    const { ok, bad } = check(edges, prog);
    const colorOf = (e: Edge) => (bad.has(`${e.from}>${e.to}`) ? BAD : PLAIN);
    const markerOf = (c: string) => (c === BAD ? 'pa-bad' : c === PROG ? 'pa-prog' : 'pa-plain');
    const backColor = ok ? PROG : BAD;
    const onBadPath = new Set([...bad].flatMap(k => k.split('>')));
    return (
        <figure className={styles.paths}>
            <div className={styles.tabs} role="tablist" aria-label="Version">
                {(['original', 'fixed'] as const).map(m => (
                    <button key={m} role="tab" aria-selected={m === mode}
                        className={m === mode ? `${styles.tab} ${styles.tabActive}` : styles.tab}
                        onClick={() => setMode(m)}>{m === 'original' ? 'Original' : 'With the fix'}</button>
                ))}
            </div>
            <div className={styles.pathsScroll}>
            <svg viewBox="0 0 620 448" className={styles.pathsSvg} role="img"
                aria-label={mode === 'original'
                    ? 'The Zune loop as blocks. The path through bb4 false, bb8 and bb5 returns to the loop test with no block where days falls.'
                    : 'The fixed Zune loop as blocks. The false branch of bb4 breaks out of the loop; every way back to the loop test passes a block where days falls.'}>
                <defs>
                    {[['pa-plain', PLAIN], ['pa-bad', BAD], ['pa-prog', PROG]].map(([id, c]) => (
                        <marker key={id} id={id} viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
                            <path d="M0,0 L10,5 L0,10 z" style={{ fill: c }} />
                        </marker>
                    ))}
                </defs>
                {edges.map((e, i) => { const c = colorOf(e); return <Arrow key={i} e={e} color={c} marker={markerOf(c)} />; })}
                <Arrow e={BACK} color={backColor} marker={markerOf(backColor)} />
                <text x={24} y={150} className={styles.pathsLabel} transform="rotate(-90 24 150)" textAnchor="middle">next trip</text>
                <Arrow e={{ from: 'bb1', to: 'out', pts: [[400, 34], [458, 34]] }} color={PLAIN} marker="pa-plain" />
                <text x={466} y={38} className={styles.pathsLabel}>loop ends</text>
                {mode === 'fixed' ? (
                    <>
                        <Arrow e={{ from: 'bb9', to: 'out', pts: [[375, 280], [418, 280]] }} color={PLAIN} marker="pa-plain" />
                        <text x={426} y={284} className={styles.pathsLabel}>leaves the loop</text>
                    </>
                ) : null}
                {nodes.map(n => <Box key={n.id} n={n} color={n.prog ? PROG : onBadPath.has(n.id) ? BAD : PLAIN} />)}
            </svg>
            </div>
            <figcaption><Prose>{NOTES[mode]}</Prose></figcaption>
        </figure>
    );
}
