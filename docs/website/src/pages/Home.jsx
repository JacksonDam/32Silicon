import {Link} from 'react-router';
import Command from '../components/Command.jsx';
import Film, {watch} from '../components/Film.jsx';
import PostList from '../components/PostList.jsx';
import Speed from '../components/Speed.jsx';
import Stage from '../components/Stage.jsx';
import programs from '../data/compatibility.json';
import first from '../data/first-names.json';
import {DISCORD, DOWNLOAD, REPO} from '../links.js';
import {posts} from '../posts.js';

const playable = programs.filter(p => p.kind === 'game' && p.status === 'plays').map(p => p.name);
const names = [...first.filter(n => playable.includes(n)), ...playable.filter(n => !first.includes(n)).sort((a, b) => a.localeCompare(b, 'en'))];

const INSTALL = `git clone ${REPO}.git
cd 32Silicon
./install.sh`;

export default function Home() {
  return (
    <>
      <Stage>
        <section data-pins="line">
          <h1><span>Run Intel Mac</span> <span>apps and games</span> <span>on Apple silicon</span></h1>
          <p><strong>32Silicon</strong> is a free and <span className="whole">open-source</span> translation layer for <span className="whole">32-bit</span> and <span className="whole">64-bit</span> Intel Mac apps and games. It runs them without Rosetta, with <strong>breakthrough performance</strong> and rapidly improving compatibility.</p>
          <div className="actions"><a className="button large" href={DOWNLOAD}>Download for Mac</a><a className="link" href="#film" onClick={watch}>Watch the video</a></div>
          <div className="actions more"><Link className="link" to="/compatibility/">See what runs</Link><a className="link" href={DISCORD}>Join the Discord</a></div>
          <p className="small">Compatible with macOS 14 or later</p>
        </section>
        <section data-pins="code">
          <h2>The code is translated as it runs</h2>
          <p>Many older Mac games were compiled for 32-bit x86 (i386), which Apple silicon cannot execute natively. 32Silicon translates x86 instructions into arm64 machine code at runtime. Its translator and interpreter are tested against 900,000 randomly generated instruction sequences using reference results recorded under Rosetta.</p>
          <p>64-bit Intel apps (x86-64) are translated too, without Rosetta. Support for them is new in version 0.6.0 and at an early stage.</p>
        </section>
        <section data-pins="cube">
          <h2>OpenGL in, Metal out</h2>
          <p>32Silicon uses a custom OpenGL-to-Metal layer to translate OpenGL draw calls to modern Metal commands at runtime, with breakneck speed.</p>
        </section>
        <section data-pins="pad">
          <h2>No extra launcher needed</h2>
          <p>Patched games start from Steam as before, with your saves. If you change your mind, Restore undoes the patch.</p>
        </section>
      </Stage>

      <Film />

      <Speed />

      <section className="part" id="runs">
        <h2>Broad and improving compatibility</h2>
        <ul className="names">{names.map(n => <li key={n}><Link to={'/compatibility/?q=' + encodeURIComponent(n)}>{n}</Link></li>)}</ul>
        <div className="actions"><Link className="button large" to="/compatibility/">Look up your game or app</Link></div>
      </section>

      <section className="part" id="install">
        <h2>Install it with one script</h2>
        <p className="lead"><code>install.sh</code> checks your Mac, downloads what it needs, builds 32Silicon and puts it in your Applications folder.</p>
        <Command>{INSTALL}</Command>
        <h3>Or download the app</h3>
        <ol className="steps">
          <li style={{'--n': 1}}><h4>Download</h4><p>Get 32Silicon from the <a href={DOWNLOAD}>releases page</a>, unzip it and move it to your Applications folder.</p></li>
          <li style={{'--n': 2}}><h4>Allow it once</h4><p>The app is not notarized yet. Open it, then go to System Settings, Privacy &amp; Security, and click Open Anyway.</p></li>
          <li style={{'--n': 3}}><h4>Patch</h4><p>Choose games from your Steam library and press Patch, or drop in any other Intel app.</p></li>
        </ol>
      </section>

      <section className="part" id="news">
        <h2>From the blog</h2>
        <PostList posts={posts.slice(0, 3)} heading="h3" />
      </section>
    </>
  );
}
