import Blog from './pages/Blog.jsx';
import Compatibility from './pages/Compatibility.jsx';
import Home from './pages/Home.jsx';
import Post from './pages/Post.jsx';
import programs from './data/compatibility.json';
import {posts} from './posts.js';

const count = kind => programs.filter(p => p.kind === kind).length;

export const pages = [
  {path: '/', Page: Home, title: '32Silicon: run 32-bit and 64-bit Intel Mac apps and games on Apple silicon',
    about: '32Silicon is a free and open-source translation layer that runs 32-bit and 64-bit Intel Mac apps and games on Apple silicon without Rosetta, with breakthrough performance and rapidly improving compatibility.'},
  {path: '/compatibility/', Page: Compatibility, title: '32Silicon Compatibility Database: which Intel Mac games and apps run',
    about: `${count('game')} games and ${count('app')} apps: what plays on Apple silicon with 32Silicon, since which version, and what is known about the rest.`},
  {path: '/blog/', Page: Blog, title: '32Silicon blog', about: 'News about 32Silicon.'},
  ...posts.map(p => ({path: `/blog/${p.slug}/`, Page: Post, post: p, title: p.title, about: p.about})),
];
export const paths = pages.map(p => p.path);

const lost = {title: 'Page not found', about: 'There is no page here.'};
export const describe = path => pages.find(p => p.path === path.replace(/\/*$/, '/')) ?? lost;
