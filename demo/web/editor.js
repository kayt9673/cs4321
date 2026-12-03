// A plain textarea over a highlighted copy of its text. Both share one font,
// padding, and wrapping rule, so the caret lines up with the colored tokens.

export const keywords = new Set([
  'SELECT', 'FROM', 'WHERE', 'AND', 'OR', 'NOT', 'IS', 'NULL', 'LIMIT', 'OFFSET', 'INNER',
  'JOIN', 'ON', 'AS', 'CREATE', 'TABLE', 'INSERT', 'INTO', 'VALUES', 'DROP', 'INTEGER', 'INT',
  'BIGINT', 'TEXT', 'ORDER', 'BY', 'GROUP', 'DISTINCT', 'LEFT', 'RIGHT', 'UPDATE', 'DELETE',
]);
const vectorFunctions = new Set(['L2_DISTANCE', 'COSINE_DISTANCE']);
const tokenPattern = /(--[^\n]*)|('(?:[^']|'')*'?)|("(?:[^"]|"")*"?)|(\b\d+(?:\.\d+)?\b)|([A-Za-z_]\w*)/g;

function tokenClass(match) {
  const [, comment, string, , number, word] = match;
  if (comment) return 'tok-comment';
  if (string) return 'tok-string';
  if (number) return 'tok-number';
  if (!word) return '';
  const upper = word.toUpperCase();
  if (upper === 'VECTOR') return 'tok-extension';
  if (vectorFunctions.has(upper)) return 'tok-function';
  return keywords.has(upper) ? 'tok-keyword' : '';
}

function highlight(target, sql) {
  const parts = [];
  let last = 0;
  for (const match of sql.matchAll(tokenPattern)) {
    if (match.index > last) parts.push(document.createTextNode(sql.slice(last, match.index)));
    const className = tokenClass(match);
    if (className) {
      const span = document.createElement('span');
      span.className = className;
      span.textContent = match[0];
      parts.push(span);
    } else {
      parts.push(document.createTextNode(match[0]));
    }
    last = match.index + match[0].length;
  }
  // A trailing newline needs one more character to give the copy its full height.
  parts.push(document.createTextNode(sql.slice(last) + ' '));
  target.replaceChildren(...parts);
}

export function attachEditor(textarea, highlightTarget, { onRun, onEdit }) {
  const sync = () => highlight(highlightTarget, textarea.value);
  textarea.addEventListener('input', () => {
    sync();
    onEdit();
  });
  textarea.addEventListener('keydown', (event) => {
    if ((event.ctrlKey || event.metaKey) && event.key === 'Enter') {
      event.preventDefault();
      onRun();
    }
  });
  return {
    get value() {
      return textarea.value;
    },
    set value(sql) {
      textarea.value = sql;
      sync();
    },
    focus() {
      textarea.focus();
    },
  };
}
