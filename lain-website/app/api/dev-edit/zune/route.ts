// TEMPORARY, for writing the Zune post (see app/blog/zune-bug-termination/editable.tsx).
// Saves the post's ordered item list into text.json, on the dev server only. Remove before publishing.

import { NextResponse } from 'next/server';
import fs from 'fs';
import path from 'path';

const TEXT = path.join(process.cwd(), 'app', 'blog', 'zune-bug-termination', 'text.json');
// every save first copies the previous text here, outside the website, so nothing is lost
const BACKUPS = path.join(process.cwd(), '..', 'local', 'linkedin', '_working_on', '0007 - The Zune Freeze', '_old', 'edits');

type Item = { t: string; text?: string; name?: string; caption?: string };
const TEXT_TYPES = new Set(['title', 'h2', 'p', 'code', 'output']);
// a fixed part is identified by its type and name; the editor may move text around them, never drop one
const signature = (xs: Item[]) => xs.filter(x => !TEXT_TYPES.has(x.t)).map(x => `${x.t}:${x.name ?? ''}`).sort().join('|');

export async function POST(req: Request) {
    if (process.env.NODE_ENV !== 'development') return new NextResponse('Not found', { status: 404 });
    const host = req.headers.get('host') || '';
    if (!/^(localhost|127\.0\.0\.1|\[::1\])(:\d+)?$/.test(host)) return new NextResponse('only from localhost', { status: 403 });

    let body: unknown;
    try { body = await req.json(); } catch { return new NextResponse('body is not JSON', { status: 400 }); }
    const items = (body as { items?: unknown })?.items;
    if (!Array.isArray(items)) return new NextResponse('missing "items"', { status: 400 });

    const current = JSON.parse(fs.readFileSync(TEXT, 'utf8')) as { _note?: string; items: Item[] };
    for (const it of items as Item[]) {
        if (!it || typeof it.t !== 'string') return new NextResponse('an item has no type', { status: 400 });
        if (TEXT_TYPES.has(it.t) && typeof it.text !== 'string') return new NextResponse(`a ${it.t} item has no text`, { status: 400 });
        if (it.caption !== undefined && typeof it.caption !== 'string') return new NextResponse('a caption is not text', { status: 400 });
    }
    if ((items as Item[]).filter(x => x.t === 'title').length !== 1) return new NextResponse('there must be exactly one title', { status: 400 });
    if (signature(items as Item[]) !== signature(current.items)) {
        return new NextResponse('the fixed parts of the page changed (a table, figure or code block was added or lost)', { status: 400 });
    }

    fs.mkdirSync(BACKUPS, { recursive: true });
    const stamp = new Date().toISOString().replace(/[:.]/g, '-');
    const backup = path.join(BACKUPS, `text_${stamp}.json`);
    fs.writeFileSync(backup, JSON.stringify(current, null, 1) + '\n');

    const next = { _note: current._note, items };
    const tmp = TEXT + '.tmp';
    fs.writeFileSync(tmp, JSON.stringify(next, null, 1) + '\n');
    fs.renameSync(tmp, TEXT);
    return NextResponse.json({ ok: true, items: (items as Item[]).length, backup });
}
