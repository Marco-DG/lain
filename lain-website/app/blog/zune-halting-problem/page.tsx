'use client';

import React from 'react';
import NaviShell from "@/components/NaviShell";
import styles from "./Article.module.css";
import ToolchainSelector from "./ToolchainSelector";

// The article text is Marco's, verbatim. Keep each paragraph as one string so it can be compared
// with his draft. The selector's data is generated (local/research/famous_bugs/website/gen_toolchains.py).

const RESPONSE_URL = "https://web.archive.org/web/20090830061109/http://forums.zune.net/412486/ShowPost.aspx";
const DRIVER_URL = "https://web.archive.org/web/20090105101718/http://pastie.org/349916";

const LOOP = `year = ORIGINYEAR;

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

export default function ZuneHaltingProblem() {
    return (
        <NaviShell layout="blog">
            <article className={styles.container}>
                <div className={styles.inner}>
                    <header className={styles.header}>
                        <span className={styles.date}>Oct 7, 2026</span>
                        <h1 className={styles.title}>
                            {"The 2008 Microsoft Zunes Bug, the Halting Problem & How Lain proves termination"}
                        </h1>
                        <p className={styles.note}>{"Note: The following is 100% handwritten, no LLM was involved."}</p>
                    </header>

                    <div className={styles.content}>
                        <p>{"Shortly after midnight Pacific time on 31 December 2008, every first-generation Microsoft's 30 GB Zune and Toshiba's Gigabeat S players, whether they were sitting idle or in the middle of playing a song, began restarting and locking up at their boot screens."}</p>

                        <p>{"Microsoft official response was to let the battery run out of power and recharge it again on January 1, 2009. Such bizarre bug and remedy worked for reasons hidden in a few lines of Zune's Freescale MC13783 real-time clock driver."}</p>

                        <p className={styles.source}>
                            {"Official response: "}<a href={RESPONSE_URL} target="_blank" rel="noopener noreferrer">{RESPONSE_URL}</a>
                        </p>
                        <p className={styles.source}>
                            {"Real-time clock C driver: "}<a href={DRIVER_URL} target="_blank" rel="noopener noreferrer">{DRIVER_URL}</a>
                        </p>

                        <h2>{"The loop"}</h2>

                        <p>{"The Zune stores the date and time internally as the numbers of days and seconds since the Microsoft epoch of January 1st 1980, and to get the current date, the driver's ConvertDays() function keeps subtracting 365 (or 366) days for each year from the \"days\" count, and adding a year to the \"year\" count."}</p>

                        <pre className={styles.code}>{LOOP}</pre>

                        <p>{"On the last day of 2008, a leap year, the \"days\" count stood at exactly 366."}</p>

                        <p>{"\"days > 365\" holds, so the loop goes around. \"IsLeapYear(2008)\" holds. And \"days > 366\" does not, neither branch runs, nothing changes, the loop goes around again. And it kept going around for the whole of 31 December 2008."}</p>

                        {/* MARCO: your text continues here. */}

                        <ToolchainSelector />

                        {/* MARCO: and/or here, after the selector and its table. */}
                    </div>
                </div>
            </article>
        </NaviShell>
    );
}
