import {useEffect, useRef, useState} from 'react';
import poster from '../assets/film.webp';

export const watch = () => document.querySelector('#film video')?.play();

export default function Film() {
  const [started, setStarted] = useState(false), video = useRef(null);
  useEffect(() => { if (started) video.current.focus({preventScroll: true}); }, [started]);
  return (
    <section className="part film" aria-label="Video">
      <div id="film">
        <video ref={video} src="https://github.com/user-attachments/assets/60123841-60ab-4ec4-a121-61405b6508ca" poster={poster} width="1920" height="1080" controls={started} preload="none" playsInline onClick={started ? undefined : watch} onPlay={() => setStarted(true)} aria-label="32Silicon video with music and text on the screen" />
        {!started && <button className="play" type="button" aria-label="Play video" onClick={watch}><svg viewBox="0 0 24 24" aria-hidden="true"><path d="M8 5v14l11-7z" /></svg></button>}
      </div>
    </section>
  );
}
