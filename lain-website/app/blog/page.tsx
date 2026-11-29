import NaviShell from "@/components/NaviShell";
import Link from "next/link";
import styles from "./Blog.module.css";

export default function BlogList() {
    return (
        <NaviShell layout="blog">
            <div className={styles.container}>
                <div className={styles.inner}>
                    <div className={styles.articles}>
                        <Link href="/blog/zune-bug-termination" className={styles.articleCard}>
                            <div className={styles.articleDate}>Oct 8, 2026</div>
                            <h2 className={styles.articleTitle}>{"The 2008 Microsoft Zune Bug, the Halting Problem & How Lain Proves Termination"}</h2>
                            <p className={styles.articleExcerpt}>
                                {"Shortly after midnight Pacific time on 31 December 2008, all first-generation Microsoft 30 GB Zune and Toshiba Gigabeat S music players, whether they were sitting idle or in the middle of playing a song, began restarting and locking up at their boot screens."}
                            </p>
                        </Link>
                        <Link href="/blog/zune-halting-problem" className={styles.articleCard}>
                            <div className={styles.articleDate}>Oct 7, 2026</div>
                            <h2 className={styles.articleTitle}>{"The 2008 Microsoft Zunes Bug, the Halting Problem & How Lain proves termination"}</h2>
                            <p className={styles.articleExcerpt}>
                                {"Shortly after midnight Pacific time on 31 December 2008, every first-generation Microsoft's 30 GB Zune and Toshiba's Gigabeat S players, whether they were sitting idle or in the middle of playing a song, began restarting and locking up at their boot screens."}
                            </p>
                        </Link>
                        <Link href="/blog/comparative-analysis-memory-safety" className={styles.articleCard}>
                            <div className={styles.articleDate}>Apr 20, 2026</div>
                            <h2 className={styles.articleTitle}>Comparative Analysis of Memory Safety: Lain vs. C/C++ Tooling</h2>
                            <p className={styles.articleExcerpt}>
                                A comparative analysis of how Lain detects memory errors (Use-after-free, leaks, buffer overflows) at compile time versus C/C++ tools like GCC, Clang, and Valgrind. Uncovering the blind spots of traditional runtime diagnostics.
                            </p>
                        </Link>
                    </div>
                </div>
            </div>
        </NaviShell>
    );
}
