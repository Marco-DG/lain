// The overview's figures. Each one draws data the generator read from a run of the compiler
// (scripts/website/gen_showcase.py, `figure`), so a figure cannot show what the compiler did not
// do.
import React from 'react';
import styles from './Figure.module.css';
import { Prose } from './Code';
import type { FigureData } from '@/lib/language';

// --- index: a slice, the values the loop's index takes, and the read past its end -------------

function IndexFigure({ d }: { d: { index: number; len: number; cells: string } }) {
    const n = Math.max(d.len, d.index + 1);
    const W = 52, H = 40, X = 168, Y = 30;
    const cx = (i: number) => X + i * W + W / 2;
    const rows: { label: string; upto: number; y: number }[] = [
        { label: 'i < haystack.len', upto: d.len - 1, y: Y + H + 52 },
        { label: 'i <= haystack.len', upto: d.index, y: Y + H + 84 },
    ];
    return (
        <svg viewBox={`0 0 ${X + n * W + 12} ${Y + H + 104}`} className={styles.svg} role="img"
            aria-label={`a slice of length ${d.len}; the read at index ${d.index} is outside it`}>
            <text x={0} y={Y + H / 2 + 5} className={styles.code}>haystack</text>
            {Array.from({ length: n }, (_, i) => {
                const outside = i >= d.len;
                return (
                    <g key={i}>
                        <rect x={X + i * W + 2} y={Y} width={W - 4} height={H}
                            className={outside ? styles.ghost : styles.cell} />
                        <text x={cx(i)} y={Y + H / 2 + 5} textAnchor="middle" className={outside ? styles.codeBad : styles.code}>
                            {outside ? '?' : `'${d.cells[i]}'`}
                        </text>
                        <text x={cx(i)} y={Y - 10} textAnchor="middle" className={outside ? styles.numBad : styles.num}>{i}</text>
                    </g>
                );
            })}
            {rows.map(r => (
                <g key={r.label}>
                    <text x={0} y={r.y + 5} className={styles.code}>{r.label}</text>
                    {Array.from({ length: r.upto + 1 }, (_, i) => (
                        <circle key={i} cx={cx(i)} cy={r.y} r={5} className={i >= d.len ? styles.dotBad : styles.dot} />
                    ))}
                </g>
            ))}
        </svg>
    );
}

// --- niche: the 256 patterns of a byte, the value's range, and where each marker sits -----------

function NicheFigure({ d }: { d: { lo: number; hi: number; markers: { name: string; value: number }[] } }) {
    const L = 8, R = 432, Y = 26, H = 30;
    const px = (v: number) => L + (v / 256) * (R - L);
    const free = d.hi + 1, last = Math.max(...d.markers.map(m => m.value));
    // The spare patterns, drawn large below the byte: one cell per marker, then the rest.
    const cells = [...d.markers.map(m => ({ top: String(m.value), name: m.name, marker: true })),
        ...(last < 255 ? [{ top: `${last + 1}–255`, name: 'unused', marker: false }] : [])];
    const ZY = Y + H + 58, CW = (R - L) / cells.length;
    return (
        <svg viewBox={`0 0 440 ${ZY + 64}`} className={styles.svg} role="img"
            aria-label={`values ${d.lo} to ${d.hi}; ${d.markers.map(m => `${m.name} is ${m.value}`).join(', ')}`}>
            <rect x={px(d.lo)} y={Y} width={px(d.hi + 1) - px(d.lo)} height={H} className={styles.values} />
            <rect x={px(free)} y={Y} width={px(256) - px(free)} height={H} className={styles.spare} />
            <text x={(px(d.lo) + px(d.hi + 1)) / 2} y={Y + H / 2 + 5} textAnchor="middle" className={styles.code}>values</text>
            {[d.lo, free, 255].map(v => (
                <text key={v} x={v === 255 ? px(256) : px(v)} y={Y - 9} textAnchor={v === 255 ? 'end' : v === d.lo ? 'start' : 'middle'}
                    className={styles.num}>{v}</text>
            ))}
            <line x1={px(free)} y1={Y + H} x2={L} y2={ZY} className={styles.zoom} />
            <line x1={px(256)} y1={Y + H} x2={R} y2={ZY} className={styles.zoom} />
            {cells.map((c, i) => (
                <g key={c.top}>
                    <rect x={L + i * CW + 2} y={ZY} width={CW - 4} height={46}
                        className={c.marker ? styles.marker : styles.ghostDim} />
                    <text x={L + i * CW + CW / 2} y={ZY + 19} textAnchor="middle" className={styles.num}>{c.top}</text>
                    <text x={L + i * CW + CW / 2} y={ZY + 37} textAnchor="middle"
                        className={c.marker ? styles.codeMarker : styles.note}>{c.name}</text>
                </g>
            ))}
        </svg>
    );
}

// --- lifecycle: a resource's steps, and the mistakes C allows ----------------------------------
// The steps and the mistakes are drawn by hand; in the `checked` variant each mistake carries the
// code the compiler refused its program with (the generator read it from the verdict).

type Mistake = { label: string; code: string | null };

function LifecycleFigure({ d, checked }: { d: { nodes: string[]; mistakes: Mistake[] }; checked: boolean }) {
    const [open, write, close] = d.nodes;
    const [leak, twice, after] = d.mistakes;
    const X = 64, W = 132, H = 36, cx = X + W / 2;
    const Y = [14, 124, 234], cy = Y.map(y => y + H / 2);
    const id = checked ? 'lc-checked' : 'lc-mistakes';
    const bad = checked ? styles.edgeStruck : styles.edgeBad;
    // A mistake's label; once refused, the code the compiler gave it under the words.
    const label = (m: Mistake, x: number, y: number, anchor: 'start' | 'middle', below = 16) => (
        <g>
            <text x={x} y={y} textAnchor={anchor} className={checked ? styles.labelStruck : styles.label}>{m.label}</text>
            {checked && m.code && <text x={x} y={y + below} textAnchor={anchor} className={styles.codeTag}>{m.code}</text>}
        </g>
    );
    const cross = (x: number, y: number) => checked && (
        <path d={`M${x - 5},${y - 5} L${x + 5},${y + 5} M${x + 5},${y - 5} L${x - 5},${y + 5}`} className={styles.cross} />
    );
    return (
        <svg viewBox="0 0 460 290" className={styles.svg} role="img"
            aria-label={`${open}, then ${write} any number of times, then ${close}; ` +
                d.mistakes.map(m => checked ? `${m.label}: refused, ${m.code}` : m.label).join('; ')}>
            <defs>
                {[['ok', styles.headOk], ['bad', styles.headBad]].map(([k, c]) => (
                    <marker key={k} id={`${id}-${k}`} viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto">
                        <path d="M0,1 L9,5 L0,9 z" className={c} />
                    </marker>
                ))}
            </defs>
            {/* the lifecycle */}
            <line x1={cx} y1={Y[0] + H} x2={cx} y2={Y[1] - 2} className={styles.edge} markerEnd={`url(#${id}-ok)`} />
            <line x1={cx} y1={Y[1] + H} x2={cx} y2={Y[2] - 2} className={styles.edge} markerEnd={`url(#${id}-ok)`} />
            <path d={`M${X},${cy[0]} C${X - 50},${cy[0]} ${X - 50},${cy[2]} ${X - 2},${cy[2]}`} className={styles.edge} markerEnd={`url(#${id}-ok)`} />
            <path d={`M${X},${cy[1] - 8} C${X - 26},${cy[1] - 26} ${X - 26},${cy[1] + 26} ${X - 2},${cy[1] + 8}`} className={styles.edge} markerEnd={`url(#${id}-ok)`} />
            {/* the mistakes */}
            <line x1={X + W} y1={cy[1]} x2={316} y2={cy[1]} className={bad} markerEnd={`url(#${id}-bad)`} />
            <rect x={318} y={Y[1]} width={110} height={H} rx={18} className={checked ? styles.leakStruck : styles.leak} />
            <text x={373} y={cy[1] + 5} textAnchor="middle" className={styles.note}>leak</text>
            {label(leak, 256, cy[1] - 9, 'middle', 29)}
            {cross(256, cy[1])}
            <path d={`M${X + W},${cy[2] - 8} C${X + W + 50},${cy[2] - 30} ${X + W + 50},${cy[2] + 30} ${X + W + 2},${cy[2] + 10}`}
                className={bad} markerEnd={`url(#${id}-bad)`} />
            {label(twice, 248, cy[2] + 4, 'start')}
            {cross(X + W + 38, cy[2] + 1)}
            <path d={`M${X + W - 14},${Y[2]} C${X + W + 26},${Y[2] - 20} ${X + W + 26},${Y[1] + H + 20} ${X + W - 12},${Y[1] + H + 2}`}
                className={bad} markerEnd={`url(#${id}-bad)`} />
            {label(after, 222, (Y[1] + H + Y[2]) / 2 + 4, 'start')}
            {cross(X + W + 16, (Y[1] + H + Y[2]) / 2)}
            {/* the steps, over the edges */}
            {[open, write, close].map((n, i) => (
                <g key={n}>
                    <rect x={X} y={Y[i]} width={W} height={H} rx={4} className={styles.step} />
                    <text x={cx} y={cy[i] + 5} textAnchor="middle" className={styles.code}>{n}</text>
                </g>
            ))}
        </svg>
    );
}

export default function Figure({ block, keywords }: { block: FigureData; keywords: string[] }) {
    const d = block.data;
    return (
        <figure className={styles.figure}>
            {block.figure === 'index' && d && <IndexFigure d={d} />}
            {block.figure === 'niche' && d && <NicheFigure d={d} />}
            {block.figure === 'lifecycle' && d && <LifecycleFigure d={d} checked={block.variant === 'checked'} />}
            {block.caption && <figcaption className={styles.caption}><Prose text={block.caption} keywords={keywords} /></figcaption>}
        </figure>
    );
}
