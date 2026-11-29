'use client';

import React from 'react';
import NaviShell from "@/components/NaviShell";
import styles from "./Post.module.css";
import {
    CompilerResults, AnalyzerResults, CommandExplorer, LainLoop, LainStep, LainRuns, AsmCompare, EnginesTable, YearProof, facts,
} from "./parts";
import { EditProvider, Title, Blocks, Item } from "./editable";

// The article is the ordered list in text.json: its text, and markers for the fixed parts drawn
// below. Open the page with ?edit=1 on the dev server to edit it in place. A {name} in the text is
// filled from the generated data (toolchains.json), so a number a run produced is never typed by hand.

const RESPONSE_URL = "https://web.archive.org/web/20090830061109/http://forums.zune.net/412486/ShowPost.aspx";
const DRIVER_URL = "https://web.archive.org/web/20090105101718/http://pastie.org/349916";
const IMG = "/blog/zune-bug-termination";

const C_LOOP = `year = ORIGINYEAR;

while (days > 365)
{
    if (IsLeapYear(year))
    {
        if (days > 366)
        {
            days -= 366;
            year += 1;
        }
    }
    else
    {
        days -= 365;
        year += 1;
    }
}`;

const WORDS = ['no', 'one', 'two', 'three', 'four', 'five', 'six', 'seven', 'eight', 'nine', 'ten', 'eleven', 'twelve'];
const w = (n: number) => (n >= 0 && n < WORDS.length ? WORDS[n] : String(n));
const VALUES: Record<string, string> = {
    clangWarnings: w(facts.clangWarnings),
    restrictionInLoop: w(facts.restrictionInLoop),
    restrictionDiagnostics: String(facts.restrictionDiagnostics),
    loopLine: String(facts.lainLoop[0]),
    leapTest: String(facts.lainLoop[0] + 1),
    innerTest: String(facts.lainLoop[0] + 2),
};
const fill = (t: string) => t.replace(/\{(\w+)\}/g, (m, k) => (k in VALUES ? VALUES[k] : m));

// Control-flow graphs rendered by Lain's debugger (dark background) and standalone LaTeX/TikZ paper figures and animations (light background).
const GRAPHS: Record<string, { width: number; maxWidth: number; ext?: string; light?: boolean; alt: string }> = {
    cfg_refused: {
        width: 1364,
        maxWidth: 1364,
        alt: "The control-flow graph of convert_days as Lain's debugger draws it, with the path bb4, bb8, bb5, bb1 that changes nothing.",
    },
    cfg_fixed: {
        width: 907,
        maxWidth: 1364,
        alt: "The control-flow graph of the fixed convert_days, where bb4 leaves the loop through bb9 and every block is proved.",
    },
    anim_code_to_paths: {
        width: 1481,
        maxWidth: 1481,
        ext: 'gif',
        light: true,
        alt: "Step-by-step animation breaking the Zune source code into its control-flow graph routes and linear transition equations.",
    },
    fig_zune_cfg: {
        width: 2126,
        maxWidth: 2126,
        light: true,
        alt: "Control-flow graphs of the original and fixed Zune loops showing the three routes from bb1 and the effect of else { break }.",
    },
    fig_step3_farkas: {
        width: 1550,
        maxWidth: 1550,
        light: true,
        alt: "Testing a linear ranking function f(days, year) = c1*days + c2*year + c0 across the three routes of the Zune loop.",
    },
    fig_zune_geometry: {
        width: 1300,
        maxWidth: 1500,
        light: true,
        alt: "Trajectory of the Zune loop in the (year, days) plane along the inductive invariant 365*year + days <= 365*1980 + days0.",
    },
    anim_step4_kernel: {
        width: 1292,
        maxWidth: 1350,
        ext: 'gif',
        light: true,
        alt: "Step-by-step animation of the 398-line kernel multiplying the hypotheses by their certificate weights and canceling variables.",
    },
    anim_step5_witness: {
        width: 1355,
        maxWidth: 1355,
        ext: 'gif',
        light: true,
        alt: "Step-by-step animation of Lain proposing the fixed point days0 = 366 and confirming the infinite loop in the IR interpreter.",
    },
};

function render(it: Item, caption: React.ReactNode): React.ReactNode {
    switch (it.t) {
        case 'sources':
            return (
                <div className={styles.sources}>
                    <div>Official response: <a href={RESPONSE_URL} target="_blank" rel="noopener noreferrer">forums.zune.net (archived)</a></div>
                    <div>Real-time clock C driver: <a href={DRIVER_URL} target="_blank" rel="noopener noreferrer">pastie.org/349916 (archived)</a></div>
                </div>
            );
        case 'c_loop':
            return <pre className={styles.code}>{C_LOOP}</pre>;
        case 'compiler_results':
            return <CompilerResults />;
        case 'analyzer_results':
            return <AnalyzerResults />;
        case 'command_explorer':
            return <CommandExplorer />;
        case 'lain_loop':
            return <LainLoop file={it.name === 'zune_fixed.ln' ? 'zune_fixed.ln' : 'zune.ln'} />;
        case 'lain_step':
            return <LainStep index={Number(it.name)} />;
        case 'lain_runs':
            return <LainRuns />;
        case 'asm_compare':
            return <AsmCompare />;
        case 'engines_table':
            return <EnginesTable />;
        case 'year_proof':
            return <YearProof />;
        case 'figure': {
            const g = GRAPHS[it.name ?? ''];
            if (!g) return null;
            const ext = g.ext ?? 'png';
            return (
                <figure className={styles.figure}>
                    <a href={`${IMG}/${it.name}.svg`} target="_blank" rel="noopener noreferrer">
                        {/* eslint-disable-next-line @next/next/no-img-element */}
                        <img
                            src={`${IMG}/${it.name}.${ext}`}
                            alt={g.alt}
                            className={g.light ? styles.lightImage : undefined}
                            style={{ width: `${(100 * g.width) / g.maxWidth}%` }}
                        />
                    </a>
                    {caption ? <figcaption>{caption}</figcaption> : null}
                </figure>
            );
        }
        case 'sources_list':
            return (
                <ul className={styles.sourceList}>
                    <li><a href={RESPONSE_URL} target="_blank" rel="noopener noreferrer">Microsoft&apos;s statement on the Zune 30 freeze</a>, Zune forums, 31 December 2008 (archived).</li>
                    <li><a href={DRIVER_URL} target="_blank" rel="noopener noreferrer">The MC13783 real-time clock driver</a>, with ConvertDays and IsLeapYear (archived).</li>
                    <li>Cade Metz, <a href="https://www.theregister.com/2008/12/31/zune_death/" target="_blank" rel="noopener noreferrer">Microsoft Zune 30GB players die en masse</a>, The Register, 31 December 2008.</li>
                    <li>Brennon Slattery, <a href="https://abcnews.go.com/Technology/PCWorld/story?id=6556581" target="_blank" rel="noopener noreferrer">Some Zunes Expire Along with 2008</a>, PC World, 31 December 2008.</li>
                    <li><a href="https://en.wikipedia.org/wiki/Zune_30" target="_blank" rel="noopener noreferrer">Zune 30</a>, Wikipedia.</li>
                    <li>ISO/IEC 9899:2011 §6.8.5 ¶6, summarised at <a href="https://en.cppreference.com/w/c/language/while" target="_blank" rel="noopener noreferrer">cppreference</a>.</li>
                    <li>A. M. Turing (1936), <a href="https://doi.org/10.1112/plms/s2-42.1.230" target="_blank" rel="noopener noreferrer"><em>On Computable Numbers, with an Application to the Entscheidungsproblem</em></a>, Proceedings of the London Mathematical Society 42, 230–265.</li>
                    <li>J. D. Hamkins and T. Nenu (2024), <a href="https://arxiv.org/abs/2407.00680" target="_blank" rel="noopener noreferrer"><em>Did Turing prove the undecidability of the halting problem?</em></a>, arXiv:2407.00680. The name &ldquo;halting problem&rdquo; is Martin Davis&apos;s, from 1958.</li>
                    <li>A. M. Turing (1949), <em>Checking a Large Routine</em>, Report of a Conference on High Speed Automatic Calculating Machines, Cambridge, 67–69, republished with commentary in F. L. Morris and C. B. Jones (1984), <a href="https://doi.org/10.1109/MAHC.1984.10017" target="_blank" rel="noopener noreferrer"><em>An Early Program Proof by Alan Turing</em></a>, Annals of the History of Computing 6(2), 139–143.</li>
                    <li>R. W. Floyd (1967), <a href="https://doi.org/10.1090/psapm/019/0235771" target="_blank" rel="noopener noreferrer"><em>Assigning Meanings to Programs</em></a>, Proceedings of Symposia in Applied Mathematics 19, AMS, 19–32.</li>
                    <li>E. W. Dijkstra (1975), <a href="https://doi.org/10.1045/360933.360975" target="_blank" rel="noopener noreferrer"><em>Guarded Commands, Nondeterminacy and Formal Derivation of Programs</em></a>, Communications of the ACM 18(8), 453–457.</li>
                    <li>A. Podelski and A. Rybalchenko (2004), <a href="https://doi.org/10.1007/978-3-540-24622-0_20" target="_blank" rel="noopener noreferrer"><em>A Complete Method for the Synthesis of Linear Ranking Functions</em></a>, VMCAI 2004, LNCS 2937, 239–251.</li>
                    <li>A. R. Bradley, Z. Manna and H. B. Sipma (2005), <a href="https://doi.org/10.1007/11513988_48" target="_blank" rel="noopener noreferrer"><em>Linear Ranking with Reachability</em></a>, CAV 2005, LNCS 3576, 491–504.</li>
                    <li>C. Alias, A. Darte, P. Feautrier and L. Gonnord (2010), <a href="https://doi.org/10.1007/978-3-642-15769-1_8" target="_blank" rel="noopener noreferrer"><em>Multi-dimensional Rankings, Program Termination, and Complexity Bounds of Flowchart Programs</em></a>, SAS 2010, LNCS 6337, 117–133.</li>
                    <li>C. Flanagan and K. R. M. Leino (2001), <a href="https://doi.org/10.1007/3-540-45251-6_29" target="_blank" rel="noopener noreferrer"><em>Houdini, an Annotation Assistant for ESC/Java</em></a>, FME 2001, LNCS 2021, 500–517.</li>
                    <li>G. C. Necula (1997), <a href="https://doi.org/10.1145/263699.263712" target="_blank" rel="noopener noreferrer"><em>Proof-Carrying Code</em></a>, POPL 1997, 106–119.</li>
                    <li>M. Heizmann, J. Hoenicke and A. Podelski (2014), <a href="https://doi.org/10.1007/978-3-319-08867-9_53" target="_blank" rel="noopener noreferrer"><em>Termination Analysis by Learning Terminating Programs</em></a>, CAV 2014, LNCS 8559, 797–813.</li>
                    <li>J. Leike and M. Heizmann (2016), <a href="https://doi.org/10.1007/978-3-662-49674-9_15" target="_blank" rel="noopener noreferrer"><em>Geometric Nontermination Arguments</em></a>, TACAS 2016, LNCS 9636, 266–283.</li>
                </ul>
            );
        default:
            return null;
    }
}

export default function ZuneBugTermination() {
    return (
        <NaviShell layout="blog" reading>
            <EditProvider fill={fill}>
            <article className={styles.container}>
                <div className={styles.inner}>
                    <header className={styles.header}>
                        <span className={styles.date}>Oct 8, 2026</span>
                        <Title />
                    </header>
                    <div className={styles.content}>
                        <Blocks render={render} />
                    </div>
                </div>
            </article>
            </EditProvider>
        </NaviShell>
    );
}
