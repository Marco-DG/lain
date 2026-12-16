import styles from "./page.module.css";
import NaviShell from "@/components/NaviShell";
import Pager from "@/components/Pager";
import Specimen from "@/components/Specimen";
import { catalog, neighbours, tree, TOTAL } from "@/lib/language";

// The home is card 000 of the overview: the pager is under the pitch from the first screen,
// and the sidebar holds the tree of every card. The two samples on the right used to be
// hand-tokenised JSX (one printed an [E001] the compiler does not print for that program);
// they are now `find` and its one-character mutation, as the compiler judged them.
export default function Home() {
  const { next } = neighbours("home");
  return (
    <NaviShell tree={tree()} current="home" build={`lain ${catalog.compiler}`}>
      <section className={styles.column}>
        <div className={styles.mainContent}>
          <h2 className={styles.title}>lain</h2>
          <span className={styles.subtitle}>systems programming language</span>

          <p className={styles.pitch}>
            Lain is a statically-typed, ahead-of-time compiled systems programming language designed for deterministic resource management and formal safety. By unifying linear logic with value-range analysis, the Lain compiler enforces memory-safe constructs and eliminates undefined behavior at compile-time with zero runtime overhead.
          </p>
        </div>
        <Pager prev={null} next={next} num={0} total={TOTAL} />
      </section>

      <Specimen specimens={catalog.home.specimens} keywords={catalog.keywords} />
    </NaviShell>
  );
}
