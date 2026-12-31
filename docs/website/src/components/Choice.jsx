import {useLayoutEffect, useRef, useState} from 'react';

// One choice out of a few, with a marker that slides to it.
export default function Choice({label, options, value, onChange}) {
  const box = useRef(null), [mark, setMark] = useState(null);
  const at = options.findIndex(o => o.value === value);
  useLayoutEffect(() => {
    const move = () => { const b = box.current.querySelectorAll('button')[at]; setMark({width: b.offsetWidth, transform: `translateX(${b.offsetLeft}px)`}); };
    move();
    const size = new ResizeObserver(move);
    size.observe(box.current);
    return () => size.disconnect();
  }, [at]);
  const step = e => {
    const by = {ArrowRight: 1, ArrowLeft: -1}[e.key];
    if (!by) return;
    const to = (at + by + options.length) % options.length;
    onChange(options[to].value); box.current.querySelectorAll('button')[to].focus();
  };
  return (
    <div className="measure" role="tablist" aria-label={label} ref={box} onKeyDown={step}>
      {mark && <span className="thumb" style={mark} />}
      {options.map(o => (
        <button key={o.value} type="button" role="tab" aria-selected={o.value === value} aria-controls={o.controls} tabIndex={o.value === value ? 0 : -1}
          onClick={() => onChange(o.value)}>{o.text}{o.count !== undefined && <small>{o.count}</small>}</button>
      ))}
    </div>
  );
}
