'use client';

import React, { useState, useEffect, useRef } from 'react';
import styles from './SpecViewer.module.css';

export interface SpecChapter {
    id: string;
    title: string;
    content: string; // HTML content, can contain tags with data-code="..."
    code?: string;   // Default code if no section is active
}

interface SpecViewerProps {
    data: SpecChapter[];
}

export default function SpecViewer({ data }: SpecViewerProps) {
    const [currentIndex, setCurrentIndex] = useState(0);
    const [activeCode, setActiveCode] = useState<string | null>(null);
    const chapter = data[currentIndex];
    const contentRef = useRef<HTMLDivElement>(null);
    const containerRef = useRef<HTMLDivElement>(null);

    const next = () => {
        if (currentIndex < data.length - 1) {
            setCurrentIndex(currentIndex + 1);
            if (containerRef.current) containerRef.current.scrollTop = 0;
        }
    };

    const prev = () => {
        if (currentIndex > 0) {
            setCurrentIndex(currentIndex - 1);
            if (containerRef.current) containerRef.current.scrollTop = 0;
        }
    };

    // Reset and Initial Code
    useEffect(() => {
        setActiveCode(chapter.code || null);
    }, [currentIndex, chapter.code]);

    // Intersection Observer for scroll-triggered code
    useEffect(() => {
        const observerOptions = {
            root: containerRef.current,
            threshold: 0.6, // Trigger when 60% of the element is visible
            rootMargin: '-10% 0px -40% 0px' // Focus on the upper-middle part of the view
        };

        const observer = new IntersectionObserver((entries) => {
            entries.forEach((entry) => {
                if (entry.isIntersecting) {
                    const code = entry.target.getAttribute('data-code');
                    if (code) {
                        // We use a small trick: the attribute contains the code directly 
                        // or we could use an ID to look up in a dictionary.
                        // For simplicity, we'll assume the code is passed or handled via a map.
                        setActiveCode(decodeURIComponent(code));
                    }
                }
            });
        }, observerOptions);

        // Find all elements with data-code in the rendered HTML
        if (contentRef.current) {
            const triggerElements = contentRef.current.querySelectorAll('[data-code]');
            triggerElements.forEach(el => observer.observe(el));
        }

        return () => observer.disconnect();
    }, [currentIndex, chapter.content]);

    const highlightLain = (code: string) => {
        let escaped = code
            .replace(/&/g, '&amp;')
            .replace(/</g, '&lt;')
            .replace(/>/g, '&gt;');

        // Derived from the lexer (src/frontends/lain/token.h), not from memory. It previously
        // highlighted `fun`, `let`, `match`, `elif` and `undefined` — none of which are Lain —
        // and omitted `effects`, `decreasing`, `assert`, `assume` and `try`. Highlighting a word
        // teaches a reader it exists. `proc` stays listed because the lexer still reserves it to
        // issue the removal diagnostic.
        const regex = /\b(func|proc|var|mov|return|type|if|else|while|for|case|try|extern|comptime|effects|decreasing|assert|assume|as|import|c_include|defer|unsafe|use|and|or|in|break|continue|nil|true|false)\b|\b(int|i8|i16|i32|i64|u8|u16|u32|u64|isize|usize|f32|f64|bool|void)\b|("[^"]*")|(\/\*[\s\S]*?\*\/|\/\/.*)/g;

        return escaped.replace(regex, (match, kw, type, str, com) => {
            if (kw) return `<span class="${styles.kw}">${kw}</span>`;
            if (type) return `<span class="${styles.type}">${type}</span>`;
            if (str) return `<span class="${styles.str}">${str}</span>`;
            if (com) return `<span class="${styles.com}">${com}</span>`;
            return match;
        });
    };

    return (
        <>
            {/* COLUMN 2: TEXT CONTENT */}
            <section className={styles.container}>
                <div className={styles.scroll} ref={containerRef}>
                    <div className={styles.chapter} key={chapter.id} ref={contentRef}>
                        <h2 className={styles.title}>{chapter.title}</h2>
                        <div className={styles.content} dangerouslySetInnerHTML={{ __html: chapter.content }} />
                    </div>
                </div>

                {/* The same bar as the overview's (components/Pager): three fixed columns, the
                    chapters on each side by name, the counter in the middle. */}
                <div className={styles.navigation}>
                    <div className={styles.navSide}>
                        {currentIndex > 0 && (
                            <button className={styles.navButton} onClick={prev}>
                                <span className={styles.navArrow}>←</span>
                                <span className={styles.navTitle}>{data[currentIndex - 1].title}</span>
                            </button>
                        )}
                    </div>
                    <div className={styles.pageInfo}>
                        <span className={styles.pageCurrent}>{String(currentIndex + 1).padStart(3, '0')}</span>
                        <span className={styles.pageDivider}>/</span>
                        <span className={styles.pageTotal}>{data.length}</span>
                    </div>
                    <div className={`${styles.navSide} ${styles.navRight}`}>
                        {currentIndex < data.length - 1 && (
                            <button className={styles.navButton} onClick={next}>
                                <span className={styles.navTitle}>{data[currentIndex + 1].title}</span>
                                <span className={styles.navArrow}>→</span>
                            </button>
                        )}
                    </div>
                </div>
            </section>

            {/* COLUMN 3: CODE PANEL */}
            <aside className={styles.codePanel}>
                <div className={styles.codeScroll}>
                    {activeCode ? (
                        <div className={styles.codeBlockContainer} key={activeCode}>
                            <pre><code dangerouslySetInnerHTML={{ __html: highlightLain(activeCode) }} /></pre>
                        </div>
                    ) : (
                        <div className={styles.noCode}>
                            // NO SPECIMEN DETECTED
                        </div>
                    )}
                </div>
            </aside>
        </>
    );
}

