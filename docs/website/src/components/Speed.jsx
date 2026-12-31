import {useEffect, useRef, useState} from 'react';
import Choice from './Choice.jsx';
import sets from '../data/speed.json';

const KINDS = [{value: 'fps', text: 'Frame rate'}, {value: 'cpu', text: 'CPU'}, {value: 'memory', text: 'Memory'}].map(k => ({...k, controls: 'bars'}));

export default function Speed() {
  const [kind, setKind] = useState('fps'), [seen, setSeen] = useState(false), bars = useRef(null);
  const {unit, games} = sets[kind], top = Math.max(...games.flatMap(g => g.bars.map(b => b[1])));
  useEffect(() => {
    const watch = new IntersectionObserver(([e]) => { if (e.isIntersecting) setSeen(true); }, {threshold: .25});
    watch.observe(bars.current);
    return () => watch.disconnect();
  }, []);
  return (
    <section className="part" id="speed">
      <h2>3.6 to 3.8x the frame rate</h2>
      <Choice label="What was measured" options={KINDS} value={kind} onChange={setKind} />
      <p className="unit">{unit}</p>
      <div className={seen ? 'bars' : 'bars flat'} id="bars" role="tabpanel" ref={bars}>
        {games.map(g => (
          <div key={g.name}><h3>{g.name}</h3>
            <ul>{g.bars.map(([who, value], i) => (
              <li key={who} className={i ? undefined : 'ours'}><i style={{'--v': value / top}} /><b>{value.toLocaleString('en')}</b><span>{who}</span></li>
            ))}</ul></div>
        ))}
      </div>
      <p className="note">32Silicon 0.3.0, macOS 27.2, 1920 × 1080, no vertical sync, average of two runs, December 2026.</p>
    </section>
  );
}
