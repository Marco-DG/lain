'use client';

// The right-hand panel. At the top, the card's programs, each with the compiler's verdict; under
// it the chosen one: the program, with the line the message is about; the compiler's message when
// it was refused; then what it produced (its output, its C, a dump, a certificate), or for a
// refused one the run anyway, when the card asks for it. Everything shown comes from
// scripts/website/gen_showcase.py.
import React, { useEffect, useState } from 'react';
import styles from './Specimen.module.css';
import Code, { Prose } from './Code';
import type { SpecimenData } from '@/lib/language';

// The chosen program is in the address, `#2` for the second, so a refusal can be linked to.
function useHashChoice(count: number): [number, (i: number) => void] {
    const [sel, setSel] = useState(0);
    useEffect(() => {
        const n = parseInt(window.location.hash.slice(1), 10);
        if (n >= 1 && n <= count) setSel(n - 1);
    }, [count]);
    const set = (i: number) => {
        setSel(i);
        const base = window.location.pathname + window.location.search;
        window.history.replaceState(null, '', i ? `${base}#${i + 1}` : base);
    };
    return [sel, set];
}

// The details of a listing (its file, the exit code, how it was produced) are behind an "i" in its
// corner, shown on hover or tap, so the first look is the program and the compiler's answer.
function Info({ lines }: { lines: string[] }) {
    return (
        <span className={styles.info}>
            <button type="button" className={styles.infoButton} aria-label={lines.join('; ')}>i</button>
            <span className={styles.infoPop} role="tooltip">
                {lines.map((l, i) => <span key={i}>{l}</span>)}
            </span>
        </span>
    );
}

export default function Specimen({ specimens, keywords }: { specimens: SpecimenData[]; keywords: string[] }) {
    const [sel, select] = useHashChoice(specimens.length);
    const [mode, setMode] = useState(0);
    const idx = Math.min(sel, specimens.length - 1);
    useEffect(() => setMode(0), [idx]);
    if (specimens.length === 0) return <aside className={styles.panel} />;

    const sp = specimens[idx];
    const accepted = sp.expect === 'pass';
    const m = sp.modes.length ? sp.modes[Math.min(mode, sp.modes.length - 1)] : null;

    return (
        <aside className={styles.panel}>
            <ul className={styles.programs}>
                {specimens.map((s, i) => (
                    <li key={i}>
                        <button className={i === idx ? `${styles.program} ${styles.programOn}` : styles.program}
                            onClick={() => select(i)} aria-pressed={i === idx}>
                            <span className={styles.name}><Prose text={s.label} keywords={keywords} /></span>
                            {s.expect === 'pass'
                                ? <span className={styles.ok}>accepted</span>
                                : <span className={styles.bad}>
                                    {s.expect === 'refused' ? 'refused' : `refused · ${s.expect}`}</span>}
                        </button>
                    </li>
                ))}
            </ul>

            <div className={styles.scroll} key={idx}>
                <div className={`${styles.box} ${styles.boxNumbered}`}>
                    <Info lines={sp.info ?? [sp.file.split('/').pop() ?? sp.file]} />
                    <Code text={sp.source} lang={sp.lang === 'cert' ? 'plain' : 'lain'} keywords={keywords} numbered
                        highlight={accepted ? null : sp.verdict.line} changes={sp.changes} />
                </div>

                {!accepted && (
                    <div className={`${styles.box} ${styles.message}`}>
                        <Info lines={sp.verdict.info ??
                            [`the compiler exited with ${sp.verdict.rc}`, 'no C was written']} />
                        <Code text={sp.verdict.text} lang="diag" keywords={keywords} />
                    </div>
                )}

                {m && (
                    <>
                        <div className={styles.modes}>
                            {sp.modes.map((x, i) => (
                                <button key={x.id} className={x === m ? `${styles.mode} ${styles.modeOn}` : styles.mode}
                                    onClick={() => setMode(i)}>{x.label}</button>
                            ))}
                        </div>
                        <div className={styles.box} key={m.id}>
                            <Info lines={[m.note]} />
                            <Code text={m.text} lang={m.id === 'c' ? 'c' : 'plain'} />
                        </div>
                    </>
                )}
            </div>
        </aside>
    );
}
