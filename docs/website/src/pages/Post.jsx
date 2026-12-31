import {Link} from 'react-router';
import {day} from '../posts.js';

const parts = {a: ({href, ...rest}) => href.startsWith('/') ? <Link to={href} {...rest} /> : <a href={href} {...rest} />};

export default function Post({post: {Text, title, date}}) {
  return (
    <article className="page">
      <time dateTime={date}>{day(date)}</time>
      <h1>{title}</h1>
      <Text components={parts} />
    </article>
  );
}
