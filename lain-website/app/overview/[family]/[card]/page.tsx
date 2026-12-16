import type { Metadata } from 'next';
import { notFound } from 'next/navigation';
import NaviShell from '@/components/NaviShell';
import CardView from '@/components/CardView';
import { catalog, lookup, neighbours, stops, tree, TOTAL } from '@/lib/language';

// A card of the overview. Only the cards with programs are pages; the others are listed in the
// tree, dim, until they are written.
export const dynamicParams = false;

type Params = { params: { family: string; card: string } };

export function generateStaticParams() {
    return stops().filter(s => s.key !== 'home').map(s => {
        const [family, card] = s.key.split('/');
        return { family, card };
    });
}

export function generateMetadata({ params }: Params): Metadata {
    const hit = lookup(params.family, params.card);
    return { title: hit ? `${hit.card.title} · Lain` : 'Lain' };
}

export default function CardPage({ params }: Params) {
    const hit = lookup(params.family, params.card);
    if (!hit) notFound();
    const key = `${params.family}/${params.card}`;
    const { prev, next, here } = neighbours(key);
    return (
        <NaviShell tree={tree()} current={key} build={`lain ${catalog.compiler}`}>
            <CardView card={hit.card}
                num={here.num} total={TOTAL} prev={prev} next={next} keywords={catalog.keywords} />
        </NaviShell>
    );
}
