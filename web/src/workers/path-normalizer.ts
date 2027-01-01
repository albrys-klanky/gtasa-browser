/**
 * Windows-style case-insensitive path normalizer for GTA:SA virtual filesystem.
 */
export function normalizeGamePath(rawPath: string): string {
  let p = rawPath.replace(/\\/g, '/').trim();
  // Strip optional Windows drive prefix like "C:/"
  if (/^[a-zA-Z]:\//.test(p)) {
    p = p.slice(3);
  }
  // Collapse duplicate slashes
  p = p.replace(/\/+/g, '/');
  // Strip leading ./ or /
  p = p.replace(/^(\.\/)+/, '').replace(/^\/+/, '');
  // Resolve . and .. segments safely
  const parts: string[] = [];
  for (const seg of p.split('/')) {
    if (!seg || seg === '.') continue;
    if (seg === '..') {
      parts.pop();
    } else {
      parts.push(seg.toLowerCase());
    }
  }
  return parts.join('/');
}
