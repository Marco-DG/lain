'use client';

import React from 'react';
import styles from './NaviShell.module.css';
import CatalogTree from './CatalogTree';
import type { TreePart } from '@/lib/language';

interface SidebarProps {
    statusLines?: string[];
    // The overview's table of contents (the home and every card); the site's links are in the top bar.
    tree?: TreePart[];
    current?: string;
    // What built the page's programs, e.g. "lain 011aff03"; it replaced a hard-coded date.
    build?: string;
}

export default function Sidebar({ statusLines, tree, current, build }: SidebarProps) {
    return (
        <aside className={tree ? `${styles.sidebar} ${styles.sidebarTree}` : styles.sidebar}>
            <div className={styles.sidebarTop}>
                {tree && current && <CatalogTree tree={tree} current={current} />}

                {statusLines && statusLines.length > 0 && (
                    <div className={styles.sysStatus}>
                        {statusLines.map((line, i) => (
                            <div key={i}>{line}</div>
                        ))}
                    </div>
                )}
            </div>

            <div className={styles.sidebarBottom}>
                <div className={styles.dataLine}></div>
                {build && <span className={styles.buildInfo}>{build}</span>}
            </div>
        </aside>
    );
}
