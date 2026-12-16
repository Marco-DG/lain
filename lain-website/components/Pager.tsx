'use client';

// The prev/next bar. It sits below the scrolling text, never inside it, in three fixed columns,
// so the counter stays in the middle and the links at the edges whatever the titles.
import Link from 'next/link';
import { useRouter } from 'next/navigation';
import { useEffect } from 'react';
import styles from './Pager.module.css';
import type { Stop } from '@/lib/language';

interface Props { prev: Stop | null; next: Stop | null; num: number; total: number }

const pad = (n: number) => String(n).padStart(3, '0');

export default function Pager({ prev, next, num, total }: Props) {
    const router = useRouter();
    useEffect(() => {
        const onKey = (e: KeyboardEvent) => {
            const t = e.target as HTMLElement | null;
            if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || t.isContentEditable)) return;
            if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
            if (e.key === 'ArrowLeft' && prev) router.push(prev.href);
            if (e.key === 'ArrowRight' && next) router.push(next.href);
        };
        window.addEventListener('keydown', onKey);
        return () => window.removeEventListener('keydown', onKey);
    }, [prev, next, router]);

    return (
        <nav className={styles.bar} aria-label="Previous and next card">
            <div className={styles.side}>
                {prev && (
                    <Link href={prev.href} className={styles.link}>
                        <span className={styles.arrow}>←</span><span className={styles.title}>{prev.title}</span>
                    </Link>
                )}
            </div>
            <div className={styles.count}>
                <span className={styles.cur}>{pad(num)}</span>
                <span className={styles.of}>/</span>
                <span>{total}</span>
            </div>
            <div className={`${styles.side} ${styles.right}`}>
                {next && (
                    <Link href={next.href} className={styles.link}>
                        <span className={styles.title}>{next.title}</span><span className={styles.arrow}>→</span>
                    </Link>
                )}
            </div>
        </nav>
    );
}
