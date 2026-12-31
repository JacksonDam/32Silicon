import {defineConfig} from 'vite';
import mdx from '@mdx-js/rollup';
import react from '@vitejs/plugin-react';

export default defineConfig({
  base: '/32Silicon/',
  plugins: [{enforce: 'pre', ...mdx()}, react({include: /\.(jsx|mdx)$/})],
  server: {port: 8032, strictPort: true},
  preview: {port: 8033, strictPort: true},
});
