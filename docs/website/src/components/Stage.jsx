import {useEffect, useRef} from 'react';
import {startPins} from '../pins.js';

export default function Stage({children}) {
  const stage = useRef(null);
  useEffect(() => startPins(stage.current), []);
  return <div className="stage" ref={stage}><div className="pins" aria-hidden="true" /><div className="story">{children}</div></div>;
}
