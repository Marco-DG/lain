'use client';

// The sidebar's table of contents: the chapters of the overview (its families), and under the
// open one its cards. One chapter is open at a time, the current one when a page loads.
import Link from 'next/link';
import { useEffect, useRef, useState } from 'react';
import styles from './CatalogTree.module.css';
import type { TreePart } from '@/lib/language';

export default function CatalogTree({ tree, current }: { tree: TreePart[]; current: string }) {
    const family = current === 'home' ? '' : current.split('/')[0];
    const [open, setOpen] = useState(family);
    const [shown, setShown] = useState(false);
    const box = useRef<HTMLElement>(null);

    useEffect(() => setOpen(family), [family]);

    // Bring the current card into view inside the tree, not the page: its chapter's title at the
    // top when the card still fits below it, the card a third of the way down otherwise.
    useEffect(() => {
        const b = box.current;
        const el = b?.querySelector('[data-current="true"]') as HTMLElement | null;
        const head = b?.querySelector('[data-chapter-here="true"]') as HTMLElement | null;
        if (!b || !el) return;
        const fits = (top: number) => el.offsetTop >= top && el.offsetTop < top + b.clientHeight - 48;
        if (fits(b.scrollTop)) return;
        const top = head ? head.offsetTop - 12 : el.offsetTop;
        b.scrollTop = fits(top) ? top : el.offsetTop - b.clientHeight / 3;
    }, [current]);

    return (
        <div className={styles.wrap}>
            <button className={styles.toggle} onClick={() => setShown(!shown)} aria-expanded={shown}>
                CONTENTS
            </button>
            <nav ref={box} className={shown ? `${styles.tree} ${styles.treeShown}` : styles.tree}
                aria-label="Overview contents">
                <Link href="/" data-current={current === 'home'}
                    className={current === 'home' ? `${styles.chapter} ${styles.here}` : styles.chapter}>
                    Introduction
                </Link>
                {tree.map(p => (
                    <div key={p.id} className={styles.part}>
                        {p.families.map(f => (
                            <div key={f.id}>
                                <button onClick={() => setOpen(open === f.id ? '' : f.id)} aria-expanded={open === f.id}
                                    data-chapter-here={f.id === family}
                                    className={f.id === family ? `${styles.chapter} ${styles.here}` : styles.chapter}>
                                    {f.title}
                                </button>
                                {open === f.id && (
                                    <div className={styles.cards}>
                                        {f.cards.map(c => c.href ? (
                                            <Link key={c.key} href={c.href} data-current={c.key === current}
                                                className={c.key === current ? `${styles.card} ${styles.cardOn}` : styles.card}>
                                                {c.title}
                                            </Link>
                                        ) : (
                                            <span key={c.key} className={`${styles.card} ${styles.todo}`} title="not written yet">
                                                {c.title}
                                            </span>
                                        ))}
                                    </div>
                                )}
                            </div>
                        ))}
                    </div>
                ))}
            </nav>
        </div>
    );
}
