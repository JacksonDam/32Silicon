import {Link} from 'react-router';
import {day} from '../posts.js';

export default function PostList({posts, heading: H}) {
  return (
    <ol className="posts">
      {posts.map(p => <li key={p.slug}><Link to={`/blog/${p.slug}/`}><time dateTime={p.date}>{day(p.date)}</time><H>{p.title}</H><p>{p.about}</p></Link></li>)}
    </ol>
  );
}
