'use client';

import React, { useState } from 'react';
import data from './toolchains.json';
import engines from './engines.json';
import styles from './Post.module.css';

// Every number, command and output shown by these parts is read from toolchains.json, which
// local/research/famous_bugs/website/gen_toolchains.py writes by running each command for real.
// Nothing here states a result of its own.

type Step = {
    tool: string; version: string; command: string; exit: number; output: string;
    binary: string | null; runLabel: string;
    diagnostics: number; linesInsideLoop: number; mentionsTermination: boolean;
    analyzer?: string;      // set on the steps the analyzer table shows
};
type Result = { day: number; command: string; stdout: string; exit: number; timedOut: boolean };
type Run = { label: string; binary: string; program: string; results: Result[] };
type Lang = {
    id: string; label: string; files: string[];
    sources: Record<string, string>; loops: Record<string, number[]>;
    steps: Step[]; runs: Run[];
};
type AsmSide = { source: string; commands: string[]; function: string; listing: string };

const LANGS = data.languages as unknown as Lang[];
const ASM = (data as unknown as { asm: { c: AsmSide; lain: AsmSide; objdump: string } }).asm;
const lang = (id: string) => LANGS.find(l => l.id === id)!;
const shortVersion = (v: string) => (v.match(/\d+\.\d+\.\d+/) || [v])[0];

// ── prose: `code` and [text](url) inside a plain string ────────────────────────────────────────
export function Prose({ children, className }: { children: string; className?: string }) {
    const parts: React.ReactNode[] = [];
    const re = /`([^`]+)`|\[([^\]]+)\]\(([^)]+)\)/g;
    let last = 0, m: RegExpExecArray | null, k = 0;
    while ((m = re.exec(children))) {
        if (m.index > last) parts.push(children.slice(last, m.index));
        if (m[1] !== undefined) parts.push(<code key={k++}>{m[1]}</code>);
        else parts.push(<a key={k++} href={m[3]} target="_blank" rel="noopener noreferrer">{m[2]}</a>);
        last = re.lastIndex;
    }
    if (last < children.length) parts.push(children.slice(last));
    return <p className={className}>{parts}</p>;
}

// ── the five compilers, one row each ───────────────────────────────────────────────────────────
// The flags a command was built with: the command without its tool, output file and source file.
const flagsOf = (cmd: string) =>
    cmd.split(' ').slice(1).filter((t, i, a) => t !== '-o' && a[i - 1] !== '-o' && t !== '--file' && a[i - 1] !== '--file' && !/\.(c|cpp|rs)$/.test(t)).join(' ');
const DEC31 = 10593;

export function CompilerResults() {
    const rows = ['c', 'cpp', 'rust'].flatMap(id => {
        const L = lang(id);
        return L.steps.filter(s => s.binary).map(s => ({ L, s, run: L.runs.find(r => r.binary === s.binary)! }));
    });
    return (
        <div className={styles.tableWrapper}>
            <table className={styles.results}>
                <thead>
                    <tr>
                        <th className={styles.left}>Compiler</th>
                        <th className={styles.left}>Flags</th>
                        <th>Loop warnings</th>
                        <th>December 31, 2008</th>
                    </tr>
                </thead>
                <tbody>
                    {rows.map(({ s, run }) => {
                        const r = run.results.find(x => x.day === DEC31)!;
                        return (
                            <tr key={s.binary!}>
                                <td className={styles.left}>
                                    <strong>{s.tool} {shortVersion(s.version)}</strong>
                                </td>
                                <td className={styles.left}><code>{flagsOf(s.command)}</code></td>
                                <td>{s.linesInsideLoop === 0 ? 'none' : s.linesInsideLoop}</td>
                                <td className={r.timedOut ? styles.hung : undefined}>{r.timedOut ? 'hangs' : r.stdout}</td>
                            </tr>
                        );
                    })}
                </tbody>
            </table>
        </div>
    );
}

// ── the static analyzers, one row each (the steps gen_toolchains.py marks `analyzer`) ───────────
export function AnalyzerResults() {
    const rows = ['c', 'cpp', 'rust', 'prover'].flatMap(id => lang(id).steps.filter(s => s.analyzer));
    return (
        <div className={styles.tableWrapper}>
            <table className={styles.results}>
                <thead>
                    <tr>
                        <th className={styles.left}>Analyzer</th>
                        <th className={styles.left}>Flags</th>
                        <th>Loop warnings</th>
                    </tr>
                </thead>
                <tbody>
                    {rows.map(s => {
                        const uaFalse = s.tool === 'ultimate' && s.output.includes('FALSE(TERM)');
                        return (
                            <tr key={s.command}>
                                <td className={styles.left}><strong>{s.analyzer} {shortVersion(s.version)}</strong></td>
                                <td className={styles.left}><code>{flagsOf(s.command)}</code></td>
                                <td className={uaFalse ? styles.hung : undefined}>
                                    {uaFalse ? 'FALSE(TERM)' : (s.linesInsideLoop === 0 ? 'none' : s.linesInsideLoop)}
                                </td>
                            </tr>
                        );
                    })}
                </tbody>
            </table>
        </div>
    );
}

// ── every command and its output, behind one click ─────────────────────────────────────────────
function Source({ name, text, loop }: { name: string; text: string; loop?: number[] }) {
    const lines = text.replace(/\n$/, '').split('\n');
    return (
        <details className={styles.sourceBox}>
            <summary>{name}</summary>
            <Listing lines={lines} first={1} mark={n => !!loop && n >= loop[0] && n <= loop[1]} />
        </details>
    );
}

// Every output is folded the same way, so the list reads as commands; a silent command says so.
function Output({ text }: { text: string }) {
    if (!text) return <p className={styles.noOutput}>no output</p>;
    const n = text.split('\n').length;
    return (
        <details className={styles.longOutput}>
            <summary>Output, {n} {n === 1 ? 'line' : 'lines'}</summary>
            <pre className={styles.output}>{text}</pre>
        </details>
    );
}

// One run, December 31, 2008, as a terminal shows it.
function Dec31({ run }: { run: Run }) {
    const r = run.results.find(x => x.day === DEC31)!;
    return (
        <pre className={styles.output}>
            <span className={styles.dim}>$ {r.command}{'\n'}</span>
            {r.timedOut ? <span className={styles.hung}>(hangs; killed by the timeout after {data.timeoutSeconds} s)</span> : r.stdout}
        </pre>
    );
}

export function CommandExplorer() {
    const [sel, setSel] = useState(LANGS[0].id);
    const L = lang(sel);
    return (
        <details className={styles.explorer}>
            <summary>All commands and their output</summary>
            <div className={styles.tabs} role="tablist" aria-label="Language">
                {LANGS.map(l => (
                    <button key={l.id} role="tab" aria-selected={l.id === sel}
                        className={l.id === sel ? `${styles.tab} ${styles.tabActive}` : styles.tab}
                        onClick={() => setSel(l.id)}>{l.label}</button>
                ))}
            </div>
            <div role="tabpanel" className={styles.panel}>
                {L.files.map(f => <Source key={f} name={f} text={L.sources[f]} loop={L.loops[f]} />)}
                {L.steps.map((s, i) => (
                    <div key={i} className={styles.step}>
                        <pre className={styles.command}>$ {s.command}</pre>
                        <Output text={s.output} />
                        {s.binary && L.runs.filter(r => r.binary === s.binary).map(r => <Dec31 key={r.binary} run={r} />)}
                    </div>
                ))}
            </div>
            <Provenance />
        </details>
    );
}

export function Provenance() {
    const v = data.versions as Record<string, string>;
    const tools = ['gcc', 'clang', 'rustc', 'clippy', 'clang-tidy', 'cppcheck']
        .map(t => `${t} ${shortVersion(v[t])}`).concat(v.ultimate ? ['Ultimate Automizer 0.3.1'] : []).join(', ');
    return (
        <p className={styles.provenance}>
            {tools}, Lain at {data.lainCommit}, on {data.machine.split(' ').filter((x: string) => !/^\d/.test(x)).join(' ')}.
            Day {DEC31} is December 31, 2008 (day 1 is January 1, 1980).
        </p>
    );
}

// ── Lain: the loop, the error, the fix, the runs ──────────────────────────────────────────────
function Listing({ lines, first, mark }: { lines: string[]; first: number; mark?: (n: number) => boolean }) {
    return (
        <pre className={styles.listing}>
            {lines.map((l, i) => {
                const n = first + i;
                return (
                    <span key={n} className={mark && mark(n) ? styles.markLine : undefined}>
                        <span className={styles.lineNo}>{String(n).padStart(3, ' ')}</span>{l + '\n'}
                    </span>
                );
            })}
        </pre>
    );
}

export function LainLoop({ file }: { file: 'zune.ln' | 'zune_fixed.ln' }) {
    const L = lang('lain');
    const [lo, hi] = L.loops[file];
    const lines = L.sources[file].split('\n').slice(lo - 1, hi);
    const isFix = file === 'zune_fixed.ln';
    // in the fixed file, mark the two lines the fix adds: `} else {` and `break`
    const b = lines.findIndex(l => l.trim() === 'break');
    return <Listing lines={lines} first={lo} mark={isFix && b > 0 ? (n => n === lo + b || n === lo + b - 1) : undefined} />;
}

export function LainStep({ index }: { index: number }) {
    const s = lang('lain').steps[index];
    return (
        <>
            <pre className={styles.command}>$ {s.command}</pre>
            {s.output ? <pre className={styles.output}>{s.output}</pre> : null}
        </>
    );
}

export function LainRuns() {
    return <Dec31 run={lang('lain').runs[0]} />;
}

// ── the two fixed functions at gcc -O2 ─────────────────────────────────────────────────────────
function AsmColumn({ title, side }: { title: string; side: AsmSide }) {
    const all = side.listing.split('\n');
    const hot = (l: string) => /0x16[de]/.test(l);
    const firstHot = all.findIndex(hot);
    let lastHot = -1;
    all.forEach((l, i) => { if (hot(l)) lastHot = i; });
    const from = Math.max(0, firstHot - 2), to = Math.min(all.length, lastHot + 3);
    const excerpt = all.slice(from, to);
    return (
        <div className={styles.asmCol}>
            <div className={styles.asmTitle}>{title}</div>
            {side.commands.map(c => <pre key={c} className={styles.command}>$ {c}</pre>)}
            <pre className={styles.asm}>
                {from > 0 ? <span className={styles.dim}>{'  ...\n'}</span> : null}
                {excerpt.map((l, i) => <span key={i} className={hot(l) ? styles.markLine : undefined}>{l.replace(/^\s+/, '  ') + '\n'}</span>)}
                {to < all.length ? <span className={styles.dim}>{'  ...\n'}</span> : null}
            </pre>
            <details className={styles.longOutput}>
                <summary>the whole function, {all.length} lines</summary>
                <pre className={styles.asm}>{all.map(l => l.replace(/^\s+/, '  ')).join('\n')}</pre>
            </details>
        </div>
    );
}

export function AsmCompare() {
    return (
        <>
            <div className={styles.asmGrid}>
                <AsmColumn title="C, with the fix" side={ASM.c} />
                <AsmColumn title="Lain, with the fix" side={ASM.lain} />
            </div>
            <p className={styles.provenance}>
                {ASM.objdump}; {data.versions.gcc}. Lines that use 365 (<code>0x16d</code>) or 366
                (<code>0x16e</code>) are marked.
            </p>
        </>
    );
}

// ── the classic examples through both engines (engines.json, from gen_engines.py) ────────────────
type Verdict = { exit: number; codes: string[]; word: string };
type EngRow = { id: string; label: string; ends: string; note: string; source: string; vra: Verdict; judge: Verdict };
type YearProof = {
    site: string; claim: { number: number; line: number; source: string };
    names: Record<string, string>; hyps: string[]; goal: string; cert: string[];
};
const ENG = engines as unknown as { lainCommit: string; limits: string; programs: EngRow[]; yearProof: YearProof };
const verdictText = (v: Verdict) => (v.word === 'proved' ? 'proved' : `refused (${v.codes.join(', ')})`);

export function EnginesTable() {
    return (
        <>
            <div className={styles.tableWrapper}>
                <table className={styles.results}>
                    <thead>
                        <tr>
                            <th className={styles.left}>Program</th>
                            <th className={styles.left}>Does it end?</th>
                            <th>The range analysis</th>
                            <th>The judge</th>
                        </tr>
                    </thead>
                    <tbody>
                        {ENG.programs.map(r => (
                            <tr key={r.id}>
                                <td className={styles.left}><Prose>{r.label}</Prose></td>
                                <td className={styles.left}>{r.ends}</td>
                                <td>{verdictText(r.vra)}</td>
                                <td>{verdictText(r.judge)}</td>
                            </tr>
                        ))}
                    </tbody>
                </table>
            </div>
            <details className={styles.sourceBox}>
                <summary>The programs, in Lain</summary>
                {ENG.programs.map(r => (
                    <div key={r.id}>
                        <Prose className={styles.provenance}>{`${r.label}${r.note ? `, ${r.note}` : ''}`}</Prose>
                        <pre className={styles.code}>{r.source.replace(/\n$/, '')}</pre>
                    </div>
                ))}
            </details>
            <p className={styles.provenance}>
                Lain at {ENG.lainCommit}: the judge, the default, and the range analysis with <code>--judge=vra</code>; each run limited to {ENG.limits}.
            </p>
        </>
    );
}

// The judge's proof that `year + 1` fits, as the kernel checked it: the hypotheses the certificate uses,
// the goal, and the certificate's steps, verbatim.
export function YearProof() {
    const p = ENG.yearProof;
    const legend = Object.entries(p.names).map(([k, v]) => `${k} is ${v}`).join(', ');
    return (
        <details className={styles.sourceBox}>
            <summary>Raw VC and certificate checked by the kernel (<code>jdump</code> output)</summary>
            <pre className={styles.output}>{[...p.hyps, p.goal, '', ...p.cert].join('\n')}</pre>
            <p className={styles.provenance}>
                Lain at {ENG.lainCommit}. {legend}, at the loop test; <code>%v33</code> is <code>year + 1</code>; <code>g</code> is the goal assumed false.
            </p>
        </details>
    );
}

export const facts = {
    clangWarnings: lang('c').steps.find(s => s.command.startsWith('clang -O2'))!.diagnostics,
    restrictionDiagnostics: lang('rust').steps.find(s => s.command.includes('clippy::restriction'))!.diagnostics,
    restrictionInLoop: lang('rust').steps.find(s => s.command.includes('clippy::restriction'))!.linesInsideLoop,
    lainLoop: lang('lain').loops['zune.ln'],
};
