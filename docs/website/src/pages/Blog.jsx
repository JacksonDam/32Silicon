import PostList from '../components/PostList.jsx';
import {posts} from '../posts.js';

export default function Blog() {
  return (
    <div className="page">
      <h1>Blog</h1>
      <p className="lead">News about 32Silicon.</p>
      <PostList posts={posts} heading="h2" />
    </div>
  );
}
