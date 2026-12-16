'use client';

// The site's bar, fixed at the top of every page: the logo on the left, the sections on the right.
import Link from 'next/link';
import { usePathname } from 'next/navigation';
import styles from './NaviShell.module.css';

const SECTIONS: [string, string][] = [
    ['/', 'OVERVIEW'], ['/reference', 'REFERENCE'], ['/docs', 'DOCUMENTATION'], ['/blog', 'BLOG'],
];

export default function TopBar() {
    const pathname = usePathname();
    const home = pathname === '/';
    const active = (href: string) =>
        href === '/' ? home || pathname.startsWith('/overview/') : pathname.startsWith(href);
    return (
        <header className={styles.topBar}>
            <Link href="/" className={styles.topBrand}>lain</Link>
            <nav className={styles.topNav}>
                {SECTIONS.map(([href, label]) => (
                    <Link key={href} href={href}
                        className={active(href) ? `${styles.topLink} ${styles.topLinkOn}` : styles.topLink}>{label}</Link>
                ))}
                <a className={styles.topLink} href="https://github.com/Marco-DG/lain" target="_blank" rel="noopener noreferrer">
                    GITHUB <span className={styles.topExternal}>↗</span>
                </a>
            </nav>
        </header>
    );
}
