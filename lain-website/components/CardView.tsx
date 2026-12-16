// One card of the overview: the mechanism's name, what it does (a line or two, or an explanation
// with the card's programs and figures in place), its syntax as the grammar states it; all the
// programs are also in the panel on the right, with their C and output. The centre column scrolls,
// the pager under it does not.
import React from 'react';
import styles from './CardView.module.css';
import Code, { Prose } from './Code';
import Specimen from './Specimen';
import Pager from './Pager';
import Figure from './Figure';
import type { CardData, ProseBlock, SpecimenData, Stop } from '@/lib/language';

// The compiler's answer under a program shown in the text: "accepted", or the code, the line and
// the first line of the message, as the compiler printed them.
function VerdictLine({ sp }: { sp: SpecimenData }) {
    if (sp.expect === 'pass') return <div className={`${styles.verdict} ${styles.verdictOk}`}>accepted</div>;
    const m = /^\[([EW]\d{3})\] Error Ln (\d+), Col \d+: (.*)$/m.exec(sp.verdict.text);
    return (
        <div className={`${styles.verdict} ${styles.verdictBad}`}>
            {m ? <><span className={styles.verdictCode}>{m[1]}</span> line {m[2]} · {m[3]}</> : 'refused'}
        </div>
    );
}

// The text written for the card, with its programs, excerpts and figures in place. The generator
// has held every `code` fragment and error code in it to the programs on the page.
function ProseBlocks({ blocks, specimens, keywords }: { blocks: ProseBlock[]; specimens: SpecimenData[]; keywords: string[] }) {
    if (!blocks.length) return null;
    const byFile = (f: string) => specimens.find(s => s.file.split('/').pop() === f);
    return (
        <div className={styles.prose}>
            {blocks.map((b, i) => {
                if (typeof b === 'string') return <p key={i}><Prose text={b} keywords={keywords} /></p>;
                if ('h' in b) return <h3 key={i} className={styles.h}><Prose text={b.h} keywords={keywords} /></h3>;
                if ('program' in b) {
                    const sp = byFile(b.program);
                    if (!sp) return null;
                    const from = b.from ?? 1;
                    return (
                        <div key={i} className={styles.inline}>
                            <Code text={sp.source.split('\n').slice(from - 1).join('\n')} lang="lain" keywords={keywords}
                                numbered first={from}
                                highlight={sp.expect === 'pass' ? null : sp.verdict.line} changes={sp.changes} />
                            <VerdictLine sp={sp} />
                        </div>
                    );
                }
                if ('excerpt' in b) return (
                    <div key={i} className={styles.inline}>
                        <Code text={b.text} lang="lain" keywords={keywords} />
                        <div className={styles.source}>{b.excerpt}</div>
                    </div>
                );
                return <Figure key={i} block={b} keywords={keywords} />;
            })}
        </div>
    );
}

interface Props {
    card: CardData;
    num: number;
    total: number;
    prev: Stop | null;
    next: Stop | null;
    keywords: string[];
}

export default function CardView(p: Props) {
    const grammar = p.card.grammar ?? [];
    return (
        <>
            <section className={styles.column}>
                <div className={styles.scroll}>
                    <article className={styles.card} key={p.card.id}>
                        <h2 className={styles.title}>{p.card.title}</h2>

                        <ProseBlocks blocks={p.card.prose ?? []} specimens={p.card.specimens ?? []} keywords={p.keywords} />

                        {grammar.length > 0 && (
                            <>
                                <div className={styles.label}>SYNTAX</div>
                                <div className={styles.grammar}>
                                    {grammar.some(g => g.rule === 'keyword') ? (
                                        // The rule is a list of words: shown as the words, from the lexer
                                        // (gen_showcase.py reads them from token.h; the grammar lists the same).
                                        <ul className={styles.words}>
                                            {p.keywords.map(w => <li key={w}>{w}</li>)}
                                        </ul>
                                    ) : (
                                        <Code text={grammar.map(g => g.text).join('\n\n')} lang="grammar" />
                                    )}
                                </div>
                            </>
                        )}
                    </article>
                </div>
                <Pager prev={p.prev} next={p.next} num={p.num} total={p.total} />
            </section>

            <Specimen specimens={p.card.specimens ?? []} keywords={p.keywords} />
        </>
    );
}
