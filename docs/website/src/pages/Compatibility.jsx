import {useEffect, useState} from 'react';
import {useLocation, useNavigationType, useSearchParams} from 'react-router';
import Choice from '../components/Choice.jsx';
import {Level, State, STATES} from '../components/State.jsx';
import programs from '../data/compatibility.json';
import {REPO, REPORT} from '../links.js';

const plain = s => s.normalize('NFD').replace(/[^\p{L}\p{N}]+/gu, '').toLowerCase();
const all = programs.map(p => ({...p, find: plain(p.name + ' ' + (p.publisher ?? ''))}));
const KINDS = [{value: 'game', text: 'Games'}, {value: 'app', text: 'Apps'}];
const shown = Object.keys(STATES).filter(s => all.some(p => p.status === s));
const FROM = {Disc: 'Disc version.', Trial: 'Trial version.', Demo: 'Demo version.', 'Mac App Store': 'Version from the Mac App Store.'};
const from = v => FROM[v] ?? (v.startsWith('Steam') ? `Version from ${v}.` : `Version ${v}.`);

const read = query => ({kind: query.get('kind') === 'apps' ? 'app' : 'game', state: STATES[query.get('state')] ? query.get('state') : '', text: query.get('q') ?? ''});

function Row({p}) {
  const facts = [p.version && from(p.version), p.seen === 'report' && p.status !== 'no' && 'Reported by a user.'].filter(Boolean).join(' ');
  const line = <><h3>{p.name}</h3><span className="publisher">{p.publisher}</span><State state={p.status} /><span className="since">{p.since && 'since ' + p.since}</span></>;
  if (!p.note && !p.online && !p.issues && !facts) return <div className="row"><div>{line}</div></div>;
  return (
    <details className="row">
      <summary>{line}</summary>
      <div className="more">
        {p.note && <p>{p.note}</p>}
        {p.online && <p>Online play on servers with Valve’s anti-cheat has not been tried. A ban there is permanent.</p>}
        {(facts || p.issues) && <p>{facts}{p.issues && <> Reports: {p.issues.map((n, i) => <span key={n}>{i ? ', ' : ''}<a href={`${REPO}/issues/${n}`}>#{n}</a></span>)}</>}</p>}
      </div>
    </details>
  );
}

export default function Compatibility() {
  const [query, setQuery] = useSearchParams(), {key} = useLocation(), came = useNavigationType();
  const [{kind, state, text}, setWish] = useState(() => read(query));
  const wish = change => setWish(old => ({...old, ...change}));
  useEffect(() => { if (came === 'PUSH') setWish(read(query)); }, [key]);
  useEffect(() => {
    const to = {...(kind === 'app' && {kind: 'apps'}), ...(state && {state}), ...(text && {q: text})};
    if (new URLSearchParams(to).toString() !== query.toString()) setQuery(to, {replace: true, preventScrollReset: true});
  }, [kind, state, text]);

  const words = plain(text), found = all.filter(p => p.find.includes(words)), count = k => found.filter(p => p.kind === k).length;
  const other = kind === 'app' ? 'game' : 'app', here = shown.filter(s => all.some(p => p.kind === kind && p.status === s));
  const choose = k => wish({kind: k, state: all.some(p => p.kind === k && p.status === state) ? state : ''});
  const type = e => {
    const next = e.target.value, hits = all.filter(p => p.find.includes(plain(next)));
    wish({text: next, ...(next && !state && hits.length && !hits.some(p => p.kind === kind) && {kind: other})});
  };
  const rows = found.filter(p => p.kind === kind && (!state || p.status === state));

  return (
    <div className="page">
      <h1>Compatibility Database</h1>
      <p className="lead">What runs with 32Silicon, from our tests and from your reports. Many programs that are missing here should run too.</p>
      <div className="tools">
        <Choice label="Kind" options={KINDS.map(k => ({...k, count: count(k.value), controls: 'list'}))} value={kind} onChange={choose} />
        <label className="search"><input type="search" placeholder="Find a game, app or publisher" aria-label="Find a game, app or publisher" autoComplete="off" spellCheck="false" value={text} onChange={type} /></label>
      </div>
      <div className="chips" role="group" aria-label="State">
        <button type="button" aria-pressed={!state} onClick={() => wish({state: ''})}>All</button>
        {here.map(s => <button key={s} type="button" aria-pressed={state === s} onClick={() => wish({state: state === s ? '' : s})}><Level state={s} />{STATES[s].text}</button>)}
      </div>
      <section className="list" id="list" role="tabpanel" aria-live="polite">
        <h2>{kind === 'app' ? 'Apps' : 'Games'}</h2>
        {rows.map(p => <Row key={p.name} p={p} />)}
      </section>
      {!rows.length && (
        <div className="none">
          <p>{count(other) ? `Nothing here, but ${count(other)} found under ${other === 'app' ? 'Apps' : 'Games'}.` : found.length ? 'Nothing in this state.' : 'Nobody has reported on this yet.'}</p>
          <a className="button" href={REPORT}>Report how it runs</a>
        </div>
      )}
      <ul className="key">{shown.map(s => <li key={s}><State state={s} /> {STATES[s].about}</li>)}</ul>
      <p className="lead">Tried something that is missing or wrong here? <a className="link" href={REPORT}>Open an issue on GitHub</a>. In the app, <b>Save Diagnostics…</b> exports files that help to find the cause.</p>
    </div>
  );
}
