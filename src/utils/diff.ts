export interface DiffLine {
  type: 'context' | 'add' | 'del';
  text: string;
  oldLine?: number;
  newLine?: number;
}

export interface DiffResult {
  lines: DiffLine[];
  additions: number;
  deletions: number;
}

export function computeLineDiff(original: string, updated: string): DiffResult {
  const a = original.replace(/\r\n/g, '\n').split('\n');
  const b = updated.replace(/\r\n/g, '\n').split('\n');

  const n = a.length;
  const m = b.length;

  // Guard against overly huge files (not expected here, max ~450 lines)
  const dp: Uint32Array[] = Array.from({ length: n + 1 }, () => new Uint32Array(m + 1));

  for (let i = n - 1; i >= 0; i--) {
    const row = dp[i];
    const nextRow = dp[i + 1];
    for (let j = m - 1; j >= 0; j--) {
      if (a[i] === b[j]) {
        row[j] = 1 + nextRow[j + 1];
      } else {
        row[j] = nextRow[j] >= row[j + 1] ? nextRow[j] : row[j + 1];
      }
    }
  }

  const lines: DiffLine[] = [];
  let i = 0;
  let j = 0;
  let oldLn = 1;
  let newLn = 1;
  let additions = 0;
  let deletions = 0;

  while (i < n && j < m) {
    if (a[i] === b[j]) {
      lines.push({ type: 'context', text: a[i], oldLine: oldLn++, newLine: newLn++ });
      i++;
      j++;
    } else if (dp[i + 1][j] >= dp[i][j + 1]) {
      lines.push({ type: 'del', text: a[i], oldLine: oldLn++ });
      deletions++;
      i++;
    } else {
      lines.push({ type: 'add', text: b[j], newLine: newLn++ });
      additions++;
      j++;
    }
  }

  while (i < n) {
    lines.push({ type: 'del', text: a[i++], oldLine: oldLn++ });
    deletions++;
  }
  while (j < m) {
    lines.push({ type: 'add', text: b[j++], newLine: newLn++ });
    additions++;
  }

  return { lines, additions, deletions };
}

export function parseBundleText(bundle: string): Record<string, string> {
  const files: Record<string, string> = {};
  const marker = /^={80}\r?\nFILE: \.\/(.+)\r?\n={80}\r?\n/gm;
  const matches: Array<{ name: string; contentStart: number; headerStart: number }> = [];

  let match: RegExpExecArray | null;
  while ((match = marker.exec(bundle)) !== null) {
    matches.push({
      name: match[1].trim(),
      contentStart: match.index + match[0].length,
      headerStart: match.index,
    });
  }

  for (let idx = 0; idx < matches.length; idx++) {
    const start = matches[idx].contentStart;
    const end = idx + 1 < matches.length ? matches[idx + 1].headerStart : bundle.length;
    files[matches[idx].name] = bundle.slice(start, end).replace(/\s+$/, '\n');
  }

  return files;
}
