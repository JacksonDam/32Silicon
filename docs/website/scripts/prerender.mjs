// Writes one finished page for every address, the 404 page and the feed.
import fs from 'node:fs';
import {describe, paths, posts, render} from '../build/server/server.js';

const SITE = 'https://jacksondam.com/32Silicon';
const safe = s => s.replace(/[&<>"]/g, c => `&#${c.charCodeAt()};`);
const template = fs.readFileSync('dist/index.html', 'utf8');

function write(file, path) {
  const {title, about} = describe(path);
  const head = [`<meta name="description" content="${safe(about)}">`, `<meta property="og:title" content="${safe(title)}">`, `<meta property="og:description" content="${safe(about)}">`,
    `<meta property="og:image" content="${SITE}/card.png">`, `<meta property="og:url" content="${SITE}${path}">`, '<meta name="twitter:card" content="summary_large_image">',
    `<link rel="alternate" type="application/rss+xml" title="32Silicon blog" href="/32Silicon/blog/feed.xml">`].join('\n');
  const page = template.replace('<title>32Silicon</title>', () => `<title>${safe(title)}</title>`).replace('<!--head-->', () => head).replace('<!--app-->', () => render(path));
  fs.mkdirSync(`dist/${file}`.replace(/[^/]*$/, ''), {recursive: true});
  fs.writeFileSync(`dist/${file}`, page);
}

for (const path of paths) write(path.slice(1) + 'index.html', path);
write('404.html', '/404');
const items = posts.map(p => `<item><title>${safe(p.title)}</title><link>${SITE}/blog/${p.slug}/</link><guid>${SITE}/blog/${p.slug}/</guid><pubDate>${new Date(p.date).toUTCString()}</pubDate><description>${safe(p.about)}</description></item>`);
fs.writeFileSync('dist/blog/feed.xml', `<?xml version="1.0" encoding="utf-8"?>\n<rss version="2.0"><channel><title>32Silicon blog</title><link>${SITE}/blog/</link><description>${safe(describe('/blog/').about)}</description>${items.join('')}</channel></rss>\n`);
console.log(`${paths.length} pages, ${posts.length} posts`);
