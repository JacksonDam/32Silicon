const files = import.meta.glob('./posts/*.mdx', {eager: true});

export const posts = Object.entries(files)
  .map(([file, {default: Text, post}]) => ({...post, Text, slug: file.slice('./posts/'.length, -'.mdx'.length)}))
  .sort((a, b) => b.date.localeCompare(a.date));

export const day = date => new Date(date).toLocaleDateString('en-GB', {day: 'numeric', month: 'long', year: 'numeric', timeZone: 'UTC'});
