'use client';

import React, { useState } from 'react';
import data from './toolchains.json';
import styles from './Article.module.css';

// Everything shown here comes from toolchains.json, which gen_toolchains.py writes by running each
// command for real (local/research/famous_bugs/website/). Nothing in this file states a result.

type Step = {
    tool: string; version: string; command: string; exit: number; output: string;
    binary: string | null; runLabel: string;
    diagnostics: number; linesInsideLoop: number; mentionsTermination: boolean;
};
type Result = { day: number; command: string; stdout: string; exit: number; timedOut: boolean };
type Run = { label: string; binary: string; program: string; results: Result[] };
type Lang = {
    id: string; label: string; files: string[];
    sources: Record<string, string>; loops: Record<string, number[]>;
    steps: Step[]; runs: Run[];
};

const LANGS = data.languages as unknown as Lang[];
const DATES: Record<number, string> = { 10592: '30 Dec 2008', 10593: '31 Dec 2008', 10594: '1 Jan 2009' };
const LONG_OUTPUT = 18;

function Source({ name, text, loop }: { name: string; text: string; loop?: number[] }) {
    const lines = text.replace(/\n$/, '').split('\n');
    return (
        <details className={styles.sourceBox}>
            <summary>{name} <span className={styles.dim}>({lines.length} lines; the year loop is lines {loop?.[0]}–{loop?.[1]})</span></summary>
            <pre className={styles.listing}>
                {lines.map((l, i) => {
                    const n = i + 1;
                    const inLoop = loop && n >= loop[0] && n <= loop[1];
                    return (
                        <span key={n} className={inLoop ? styles.loopLine : undefined}>
                            <span className={styles.lineNo}>{String(n).padStart(3, ' ')}</span>{l + '\n'}
                        </span>
                    );
                })}
            </pre>
        </details>
    );
}

function Output({ text }: { text: string }) {
    if (!text) return <pre className={styles.output}><span className={styles.dim}>(no output)</span></pre>;
    const n = text.split('\n').length;
    if (n <= LONG_OUTPUT) return <pre className={styles.output}>{text}</pre>;
    return (
        <details className={styles.longOutput}>
            <summary>{n} lines of output</summary>
            <pre className={styles.output}>{text}</pre>
        </details>
    );
}

function Runs({ run }: { run: Run }) {
    return (
        <div className={styles.tableWrapperTight}>
            <table className={styles.runTable}>
                <thead>
                    <tr><th>Date</th><th>Command</th><th>Printed</th><th>Exit</th></tr>
                </thead>
                <tbody>
                    {run.results.map(r => (
                        <tr key={r.day}>
                            <td>{DATES[r.day]}</td>
                            <td><code>{r.command}</code></td>
                            <td className={r.timedOut ? styles.hung : undefined}>
                                {r.stdout || (r.timedOut ? `nothing: stopped by timeout after ${data.timeoutSeconds} s` : '(nothing)')}
                            </td>
                            <td>{r.exit}</td>
                        </tr>
                    ))}
                </tbody>
            </table>
        </div>
    );
}

// The summary names each command without its output file and source file; the full command is
// shown above, in its language's tab.
function shortCommand(cmd: string): string {
    return cmd.replace(/\s-o\s\S+/g, '').replace(/\s-c(?=\s|$)/, '').replace(/\s\S+\.(c|cpp|rs)$/, '');
}

function Summary() {
    return (
        <div className={styles.tableWrapper}>
            <table className={styles.summary}>
                <thead>
                    <tr>
                        <th className={styles.left}>Command</th>
                        <th>Diagnostics</th>
                        <th>In the year loop</th>
                        <th>Mentions termination</th>
                        {data.days.map(d => {
                            const [day, mon, year] = DATES[d].split(' ');
                            return <th key={d}>{day} {mon}<br /><span className={styles.dim}>{year}</span></th>;
                        })}
                    </tr>
                </thead>
                <tbody>
                    {LANGS.flatMap(L => L.steps.map((s, i) => {
                        const run = s.binary ? L.runs.find(r => r.binary === s.binary) : undefined;
                        return (
                            <tr key={L.id + i}>
                                <td className={styles.left}>
                                    <span className={styles.langTag}>{L.label}</span>
                                    <code>{shortCommand(s.command).split(' ').map((t, k) => (
                                        <React.Fragment key={k}>{k > 0 && ' '}<span className={styles.nowrap}>{t}</span></React.Fragment>
                                    ))}</code>
                                </td>
                                <td>{s.diagnostics}</td>
                                <td>{s.linesInsideLoop}</td>
                                <td className={s.mentionsTermination ? styles.resLain : undefined}>{s.mentionsTermination ? 'yes' : 'no'}</td>
                                {data.days.map(d => {
                                    if (!run) return <td key={d} className={styles.dim}>{s.exit !== 0 && L.id === 'lain' ? 'not built' : '—'}</td>;
                                    const r = run.results.find(x => x.day === d)!;
                                    return <td key={d} className={r.timedOut ? styles.hung : undefined}>{r.timedOut ? 'hangs' : r.stdout}</td>;
                                })}
                            </tr>
                        );
                    }))}
                </tbody>
            </table>
        </div>
    );
}

export default function ToolchainSelector() {
    const [sel, setSel] = useState(LANGS[0].id);
    const L = LANGS.find(l => l.id === sel)!;
    return (
        <section className={styles.toolchains}>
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
                        <div className={styles.stepHead}>
                            <span className={styles.toolName}>{s.tool}</span>
                            <span className={styles.dim}>{s.version}</span>
                        </div>
                        <pre className={styles.command}>$ {s.command}</pre>
                        <Output text={s.output} />
                        <div className={styles.stepFoot}>
                            exit {s.exit} · {s.diagnostics} diagnostic{s.diagnostics === 1 ? '' : 's'} · {s.linesInsideLoop} inside the year loop
                        </div>
                        {s.binary && L.runs.filter(r => r.binary === s.binary).map(r => <Runs key={r.binary} run={r} />)}
                    </div>
                ))}
            </div>

            <Summary />

            <p className={styles.provenance}>
                Run on {data.machine}, {data.generated}. {Object.values(data.versions).join('; ')}.
                {' '}Every program was run as <code>timeout {data.timeoutSeconds} ./BINARY DAY</code>, where
                day 1 is 1 January 1980; exit 124 means the timeout stopped it.
            </p>
        </section>
    );
}
