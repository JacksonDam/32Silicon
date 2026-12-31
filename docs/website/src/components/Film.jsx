import {useEffect, useRef, useState} from 'react';
import poster from '../assets/film.webp';

export const watch = () => document.querySelector('#film video')?.play();

export default function Film() {
  const [started, setStarted] = useState(false), video = useRef(null);
  useEffect(() => { if (started) video.current.focus({preventScroll: true}); }, [started]);
  return (
    <section className="part film" aria-label="Video">
      <div id="film">
        <video ref={video} src="https://github.com/user-attachments/assets/60123841-60ab-4ec4-a121-61405b6508ca" poster={poster} width="1920" height="1080" controls={started} preload="none" playsInline onPlay={() => setStarted(true)} aria-label="32Silicon video with music and text on the screen" />
        {!started && <button className="button large" type="button" onClick={watch}><svg viewBox="0 0 16 18" aria-hidden="true"><path d="M1.5 1.8v14.4a1 1 0 0 0 1.5.9l12-7.2a1 1 0 0 0 0-1.8L3 .9a1 1 0 0 0-1.5.9z" /></svg>Watch the video <small>0:33</small></button>}
      </div>
    </section>
  );
}
