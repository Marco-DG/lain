// The language catalog: one card per mechanism. `app/language.generated.json` is written by
// scripts/website/gen_showcase.py from showcase/catalog.json, and every program, verdict, C
// listing, dump and certificate in it is what the compiler printed. Nothing here is typed by hand.
import raw from '@/app/language.generated.json';

export interface Mode { id: string; label: string; text: string; note: string }
// `info` replaces the default notes behind the message's "i" (a refused certificate is not a
// refused program, so "the compiler exited with" would mislead).
export interface Verdict { rc: number; text: string; code: string | null; line: number | null; info?: string[] }
// What a program changes from the one it is compared with: a line with its changed spans, or a
// line added whole (spans null).
export interface Change { line: number; spans: number[][] | null }
export interface SpecimenData {
    label: string; file: string; source: string; expect: string; verdict: Verdict; modes: Mode[];
    changes?: Change[];
    // A source that is not a Lain program: `cert`, a certificate given back to the checker.
    lang?: string; info?: string[];
}
export interface GrammarRule { rule: string; text: string }
// The text written for a card: paragraphs (with `code`), headings, one of the card's programs shown
// in place with its verdict, lines cut out of the standard library, and figures whose data the
// generator read from a run of the compiler.
export interface FigureData { figure: string; caption: string; variant?: string; data?: any }
export interface Excerpt { excerpt: string; text: string; lines: number[][] }
// A program shown from line `from` on leaves out what every program of the card begins with.
export type ProseBlock = string | FigureData | { h: string } | { program: string; from?: number } | Excerpt;
export interface CardData {
    id: string; title: string; spec?: string; grammar?: GrammarRule[];
    specimens?: SpecimenData[]; prose?: ProseBlock[];
}
export interface FamilyData { id: string; title: string; spec: string; cards: CardData[] }
export interface PartData { id: string; title: string; families: FamilyData[] }
export interface Catalog {
    compiler: string; keywords: string[];
    home: { title: string; specimens: SpecimenData[] }; parts: PartData[];
}

export const catalog = raw as unknown as Catalog;

// What the sidebar tree and the pager need, and nothing else: the tree goes to the client on
// every page, the programs only to the page that shows them.
export interface TreeCard { key: string; num: number; title: string; href: string | null; codes: string[] }
export interface TreeFamily { id: string; title: string; spec: string; cards: TreeCard[] }
export interface TreePart { id: string; title: string; families: TreeFamily[] }
export interface Stop { key: string; num: number; href: string; title: string }

const codesOf = (c: CardData) =>
    Array.from(new Set((c.specimens ?? []).map(s => s.expect).filter(e => e !== 'pass')));

export function tree(): TreePart[] {
    let n = 0;
    return catalog.parts.map(p => ({
        id: p.id, title: p.title,
        families: p.families.map(f => ({
            id: f.id, title: f.title, spec: f.spec,
            cards: f.cards.map(c => ({
                key: `${f.id}/${c.id}`, num: ++n, title: c.title,
                href: c.specimens ? `/overview/${f.id}/${c.id}` : null, codes: codesOf(c),
            })),
        })),
    }));
}

export const TOTAL = catalog.parts.reduce((a, p) => a + p.families.reduce((b, f) => b + f.cards.length, 0), 0);

// The pager walks the written cards in catalog order, the home first; a card not written yet is
// in the tree but not on the way.
export function stops(): Stop[] {
    const out: Stop[] = [{ key: 'home', num: 0, href: '/', title: 'Introduction' }];
    for (const p of tree()) for (const f of p.families) for (const c of f.cards)
        if (c.href) out.push({ key: c.key, num: c.num, href: c.href, title: c.title });
    return out;
}

export function neighbours(key: string) {
    const s = stops();
    const i = s.findIndex(x => x.key === key);
    return { prev: i > 0 ? s[i - 1] : null, next: i >= 0 && i + 1 < s.length ? s[i + 1] : null, here: s[i] };
}

export function lookup(family: string, card: string) {
    for (const p of catalog.parts) for (const f of p.families) {
        if (f.id !== family) continue;
        const c = f.cards.find(x => x.id === card);
        if (c && c.specimens) return { part: p, family: f, card: c };
    }
    return null;
}
