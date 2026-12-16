import React from 'react';
import styles from './Code.module.css';

type Node = React.ReactNode;

// Types are not keywords in Lain (they are names), so they come from this list; the keywords come
// from the lexer through the generated catalog, never from memory.
const TYPES = new Set(['int', 'i8', 'i16', 'i32', 'i64', 'u8', 'u16', 'u32', 'u64', 'isize', 'usize',
    'f32', 'f64', 'bool', 'void']);

function scan(line: string, re: RegExp, cls: (m: RegExpExecArray) => string | undefined): Node[] {
    const out: Node[] = [];
    let last = 0;
    re.lastIndex = 0;
    let m: RegExpExecArray | null;
    while ((m = re.exec(line))) {
        if (m[0] === '') { re.lastIndex++; continue; }
        if (m.index > last) out.push(line.slice(last, m.index));
        const c = cls(m);
        out.push(c ? <span key={m.index} className={c}>{m[0]}</span> : m[0]);
        last = m.index + m[0].length;
    }
    if (last < line.length) out.push(line.slice(last));
    return out;
}

// `requires`, `ensures` and `old` are names except in a contract (a line starting with one), so they
// are coloured as keywords only there.
const CONTRACT = /^\s*(requires|ensures)\s+(?!=[^=])\S/;
const CONTRACT_WORDS = ['requires', 'ensures', 'old'];
export function contractKeywords(line: string, kw: Set<string>): Set<string> {
    return CONTRACT.test(line) ? new Set([...Array.from(kw), ...CONTRACT_WORDS]) : kw;
}

// Block comments nest and may span lines: for each line, the [start, end) ranges inside one.
function blockComments(lines: string[]): number[][][] {
    let depth = 0;
    return lines.map(l => {
        const out: number[][] = [];
        let start = depth > 0 ? 0 : -1;
        for (let i = 0; i < l.length; i++) {
            if (depth === 0) {
                if (l[i] === '"' || l[i] === "'") {
                    const q = l[i++];
                    while (i < l.length && l[i] !== q) i += l[i] === '\\' ? 2 : 1;
                } else if (l.startsWith('//', i)) break;
                else if (l.startsWith('/*', i)) { depth = 1; start = i++; }
            } else if (l.startsWith('/*', i)) { depth++; i++; }
            else if (l.startsWith('*/', i)) {
                depth--; i++;
                if (depth === 0) { out.push([start, i + 1]); start = -1; }
            }
        }
        if (depth > 0) out.push([start, l.length]);
        return out;
    });
}

// Paints [a, b) of a Lain line: the parts inside a block comment as comments, the rest by lainLine.
function lainPainter(line: string, kw: Set<string>, comments: number[][]) {
    return (a: number, b: number): Node[] => {
        const out: Node[] = [];
        let at = a;
        for (const [s, e] of comments) {
            if (e <= at || s >= b) continue;
            const s2 = Math.max(s, at), e2 = Math.min(e, b);
            if (s2 > at) out.push(<React.Fragment key={`l${at}`}>{lainLine(line.slice(at, s2), kw)}</React.Fragment>);
            out.push(<span key={`b${s2}`} className={styles.com}>{line.slice(s2, e2)}</span>);
            at = e2;
        }
        if (at < b) out.push(<React.Fragment key={`l${at}`}>{lainLine(line.slice(at, b), kw)}</React.Fragment>);
        return out;
    };
}

const LAIN = /(\/\/.*$)|("(?:[^"\\]|\\.)*")|('(?:[^'\\]|\\.)+')|(@[A-Za-z_]\w*)|([A-Za-z_]\w*)/g;
export function lainLine(line: string, kw: Set<string>): Node[] {
    return scan(line, LAIN, m =>
        m[1] ? styles.com : (m[2] || m[3]) ? styles.str : m[4] ? styles.builtin :
            m[5] ? (kw.has(m[5]) ? styles.kw : TYPES.has(m[5]) ? styles.type : undefined) : undefined);
}

const C = /(\/\/.*$|\/\*.*?\*\/)|(__attribute__\(\((?:[^()]|\([^()]*\))*\)\)|__builtin_\w+)|\b(return|if|else|goto|while|for|restrict|const|static|inline)\b|\b(_Bool|void|char|int|unsigned|size_t|u?int\d+_t|Slice_\w+)\b|("(?:[^"\\]|\\.)*")/g;
function cLine(line: string): Node[] {
    return scan(line, C, m => m[1] ? styles.com : m[2] ? styles.attr : m[3] ? styles.kw : m[4] ? styles.type : m[5] ? styles.str : undefined);
}

// The compiler's output: the code and message, the excerpt with its gutter and caret, and the
// explanation under it (the route through the loop, the input that breaks the program).
function diagLines(lines: string[], kw: Set<string>): Node[][] {
    let above = '';
    return lines.map((line, i) => {
        const head = line.match(/^\[(E\d{3})\](.*)$/);
        if (head) return [<span key="c" className={styles.diagCode}>[{head[1]}]</span>,
            <span key="h" className={styles.diagHead}>{head[2]}</span>];
        if (/^\s*-->/.test(line)) return [<span key="d" className={styles.diagDim}>{line.trim()}</span>];
        const g = line.match(/^\s*(\d*)\s*\|(.*)$/);
        if (g) {
            const gutter = <span key="g" className={styles.gutter}>{g[1]} |</span>;
            const caret = g[2].match(/^(\s*)(\^.*)$/);
            if (caret) return [gutter,
                // Highlighted like the line above, since a bold keyword is wider than a plain one.
                <span key="p" className={styles.hidden}>{lainLine(above.slice(0, caret[1].length), kw)}</span>,
                <span key="c" className={styles.diagCaret}>{caret[2]}</span>];
            if (g[1]) above = g[2];
            return [gutter, ...lainLine(g[2], kw)];
        }
        return [<span key={`n${i}`} className={styles.diagNote}>{line.trim()}</span>];
    });
}

function Grammar({ text }: { text: string }) {
    const cells: Node[] = [];
    text.split('\n').forEach((line, i) => {
        // A rule name breaks at no hyphen: `loop-invariant` stays on one line.
        const body = (s: string) => scan(s, /(%.*$)|("(?:[^"\\]|\\.)*")|([\[\]{}()|])|([a-z][a-z0-9]*(?:-[a-z0-9]+)+)/g,
            m => m[1] ? styles.com : m[2] ? styles.attr : m[3] ? styles.meta : m[4] ? styles.nt : undefined);
        if (!line.trim()) { cells.push(<div key={`g${i}`} className={styles.gGap} />); return; }
        // The rule's name and ::= on a line of their own, the right-hand side indented under them,
        // each alternative after a | in the first column: it fits any width and keeps its columns.
        const rule = line.match(/^([a-z][a-z0-9-]*)\s+::=\s*(.*)$/);
        if (rule) {
            cells.push(<div key={`h${i}`} className={styles.gHead}>
                <span className={styles.gName}>{rule[1]}</span> <span className={styles.gOp}>::=</span>
            </div>);
            if (rule[2].trim()) cells.push(<span key={`a${i}`} />, <span key={`c${i}`} className={styles.gBody}>{body(rule[2])}</span>);
            return;
        }
        const alt = line.match(/^\s+\|\s*(.*)$/);
        cells.push(<span key={`a${i}`} className={styles.gBar}>{alt ? '|' : ''}</span>,
            <span key={`c${i}`} className={styles.gBody}>{body(alt ? alt[1] : line.trim())}</span>);
    });
    return <div className={styles.grammar}>{cells}</div>;
}

// A line with the spans this program changed from the one it is compared with marked.
function markedLine(length: number, spans: number[][], paint: (a: number, b: number) => Node[]): Node[] {
    const out: Node[] = [];
    let at = 0;
    spans.forEach(([s, e], i) => {
        if (s > at) out.push(<React.Fragment key={`p${i}`}>{paint(at, s)}</React.Fragment>);
        out.push(<span key={`m${i}`} className={styles.changed}>{paint(s, e)}</span>);
        at = e;
    });
    if (at < length) out.push(<React.Fragment key="rest">{paint(at, length)}</React.Fragment>);
    return out;
}

// Prose with `code` in it: the code in the listings' font and colours (a keyword purple, a type teal).
export function Prose({ text, keywords }: { text: string; keywords: string[] }) {
    const kw = new Set(keywords);
    return (
        <>
            {text.split('`').map((s, i) => (i % 2
                ? <code key={i} className={styles.inline}>
                    {lainLine(s, contractKeywords(s, kw))}</code>
                : <React.Fragment key={i}>{s}</React.Fragment>))}
        </>
    );
}

export type Lang = 'lain' | 'c' | 'grammar' | 'diag' | 'plain';

interface Props {
    text: string;
    lang: Lang;
    keywords?: string[];
    numbered?: boolean;
    highlight?: number | null;
    changes?: { line: number; spans: number[][] | null }[];
    // The number of the first line shown, when the listing is the end of a longer file; `highlight`
    // and `changes` count in the file's lines.
    first?: number;
}

export default function Code({ text, lang, keywords = [], numbered = false, highlight = null, changes = [], first = 1 }: Props) {
    if (lang === 'grammar') return <Grammar text={text} />;
    const kw = new Set(keywords);
    const lines = text.split('\n');
    const changed = new Map(changes.map(c => [c.line, c.spans]));
    const blocks = lang === 'lain' ? blockComments(lines) : [];
    const rendered: Node[][] = lang === 'diag' ? diagLines(lines, kw) : lines.map((l, i) => {
        const spans = changed.get(i + first);
        if (lang === 'c') return cLine(l);
        const paint = lang === 'lain' ? lainPainter(l, contractKeywords(l, kw), blocks[i])
            : (a: number, b: number) => [l.slice(a, b) as Node];
        return spans ? markedLine(l.length, spans, paint) : paint(0, l.length);
    });
    const rowClass = (i: number) => i + first === highlight ? `${styles.row} ${styles.rowHit}`
        : changed.has(i + first) && changed.get(i + first) === null ? `${styles.row} ${styles.rowChanged}` : styles.row;
    // Rows are blocks, so a blank line needs a character to keep its height.
    const body = (i: number) => (lines[i] === '' ? ' ' : rendered[i]);
    return (
        <pre className={lang === 'lain' || lang === 'c' ? `${styles.listing} ${styles.nowrap}` : styles.listing}>
            {lines.map((_, i) => numbered ? (
                <div key={i} className={rowClass(i)}>
                    <span className={styles.ln}>{i + first}</span>
                    <span className={styles.text}>{body(i)}</span>
                </div>
            ) : (
                <div key={i} className={styles.text}>{body(i)}</div>
            ))}
        </pre>
    );
}
