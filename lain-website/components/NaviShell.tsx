'use client';

import React from 'react';
import styles from './NaviShell.module.css';
import Sidebar from './Sidebar';
import TopBar from './TopBar';
import type { TreePart } from '@/lib/language';

interface NaviShellProps {
    children: React.ReactNode;
    statusLines?: string[];
    layout?: 'default' | 'docs' | 'blog';
    // Reading mode: the CRT overlays cover the sidebar only, so long text sits on a clean surface.
    reading?: boolean;
    // The overview's table of contents and the card on screen; see Sidebar.
    tree?: TreePart[];
    current?: string;
    build?: string;
}

export default function NaviShell({ children, statusLines, layout = 'default', reading = false, tree, current, build }: NaviShellProps) {
    // The sidebar holds the overview's contents; a page without them has no sidebar column.
    const side = !!tree || !!statusLines?.length;
    const shellClass = [styles.naviShell, layout === 'docs' ? styles.naviShellDocs : layout === 'blog' ? styles.naviShellBlog : '',
        side ? '' : styles.noSidebar].filter(Boolean).join(' ');

    return (
        <>
            <div className={reading ? `${styles.noise} ${styles.overlayReading}` : styles.noise}></div>
            <div className={reading ? `${styles.scanlines} ${styles.overlayReading}` : styles.scanlines}></div>
            <div className={reading ? `${styles.vignette} ${styles.overlayReading}` : styles.vignette}></div>
            <div className={reading ? `${styles.flicker} ${styles.overlayReading}` : styles.flicker}></div>

            <main className={styles.container}>
                <TopBar />
                <div className={shellClass}>
                    {side && <Sidebar statusLines={statusLines} tree={tree} current={current} build={build} />}
                    {children}
                </div>
            </main>
        </>
    );
}
