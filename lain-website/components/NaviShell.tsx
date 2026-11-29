'use client';

import React from 'react';
import styles from './NaviShell.module.css';
import Sidebar from './Sidebar';

interface NaviShellProps {
    children: React.ReactNode;
    statusLines?: string[];
    layout?: 'default' | 'docs' | 'blog';
    // Reading mode: the CRT overlays cover the sidebar only, so long text sits on a clean surface.
    reading?: boolean;
}

export default function NaviShell({ children, statusLines, layout = 'default', reading = false }: NaviShellProps) {
    const shellClass = layout === 'docs'
        ? `${styles.naviShell} ${styles.naviShellDocs}`
        : layout === 'blog'
            ? `${styles.naviShell} ${styles.naviShellBlog}`
            : styles.naviShell;

    return (
        <>
            <div className={reading ? `${styles.noise} ${styles.overlayReading}` : styles.noise}></div>
            <div className={reading ? `${styles.scanlines} ${styles.overlayReading}` : styles.scanlines}></div>
            <div className={reading ? `${styles.vignette} ${styles.overlayReading}` : styles.vignette}></div>
            <div className={reading ? `${styles.flicker} ${styles.overlayReading}` : styles.flicker}></div>

            <main className={styles.container}>
                <div className={shellClass}>
                    <Sidebar statusLines={statusLines} />
                    {children}
                </div>
            </main>
        </>
    );
}
