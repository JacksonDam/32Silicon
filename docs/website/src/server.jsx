import {StrictMode} from 'react';
import {renderToString} from 'react-dom/server';
import {StaticRouter} from 'react-router';
import App from './App.jsx';

export {describe, paths} from './routes.jsx';
export {posts} from './posts.js';

export const render = path => renderToString(
  <StrictMode><StaticRouter basename="/32Silicon/" location={'/32Silicon' + path}><App /></StaticRouter></StrictMode>);
