import {StrictMode} from 'react';
import {createRoot, hydrateRoot} from 'react-dom/client';
import {BrowserRouter} from 'react-router';
import App from './App.jsx';

const root = document.getElementById('root');
const app = <StrictMode><BrowserRouter basename="/32Silicon/"><App /></BrowserRouter></StrictMode>;

// The built pages hold the text already. An address with a search differs from it and is drawn afresh.
if (root.firstElementChild && !location.search) hydrateRoot(root, app);
else createRoot(root).render(app);
