import {useState} from 'react';

export default function Command({children}) {
  const [copied, setCopied] = useState(false);
  const copy = async () => { await navigator.clipboard.writeText(children); setCopied(true); setTimeout(() => setCopied(false), 1800); };
  return <div className="command"><pre><code>{children}</code></pre><button type="button" className="button" onClick={copy} aria-live="polite">{copied ? 'Copied' : 'Copy'}</button></div>;
}
