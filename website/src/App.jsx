import {useEffect, useLayoutEffect, ViewTransition} from 'react';
import {Link, NavLink, Route, Routes, useLocation, useNavigationType} from 'react-router';
import {describe, pages} from './routes.jsx';
import {DISCORD, DOWNLOAD, REPO} from './links.js';

const BASE = import.meta.env.BASE_URL;

function Header() {
  return (
    <header className="bar">
      <Link className="home" to="/" aria-label="32Silicon, start page"><img src={BASE + 'icon-180.png'} width="180" height="180" alt="" /><span>32Silicon</span></Link>
      <nav aria-label="Main">
        <NavLink to="/compatibility/">Compatibility<span className="roomy"> Database</span></NavLink>
        <NavLink to="/blog/">Blog</NavLink>
        <a className="web" href={REPO}>GitHub</a>
      </nav>
      <a className="button" href={DOWNLOAD}>Download</a>
    </header>
  );
}

function Footer() {
  return (
    <footer className="foot">
      <nav aria-label="More"><a href={REPO}>GitHub</a><a href={DISCORD}>Discord</a><a href={REPO + '/releases'}>All releases</a><a href={BASE + 'blog/feed.xml'}>RSS</a></nav>
      <p>32Silicon is free and open source under the MIT licence. It is not made or endorsed by Apple, Valve or the publishers of the programs named here. Games and apps are not included.</p>
    </footer>
  );
}

const Lost = () => (
  <div className="page"><h1>There is no page here</h1>
    <p className="lead">The address may have changed. Try the <Link to="/compatibility/">Compatibility Database</Link> or the <Link to="/">start page</Link>.</p></div>
);

export default function App() {
  const {pathname} = useLocation(), kind = useNavigationType();
  useEffect(() => { document.title = describe(pathname).title; }, [pathname]);
  useLayoutEffect(() => { if (kind === 'PUSH') scrollTo({top: 0, behavior: 'instant'}); }, [pathname]);
  return (
    <>
      <a className="skip" href="#content">Skip to content</a>
      <Header />
      <ViewTransition key={pathname} update="none">
        <main id="content">
          <Routes>
            {pages.map(({path, Page, post}) => <Route key={path} path={path} element={<Page post={post} />} />)}
            <Route path="*" element={<Lost />} />
          </Routes>
        </main>
      </ViewTransition>
      <Footer />
    </>
  );
}
