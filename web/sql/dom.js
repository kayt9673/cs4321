export function el(tag, className, ...children) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  node.append(...children.filter((child) => child !== null && child !== undefined && child !== false));
  return node;
}

export const code = (text) => el('code', '', String(text));
export const note = (text) => el('p', 'note', text);
export const plural = (count, word) => `${count} ${word}${count === 1 ? '' : 's'}`;
export const formatMs = (ms = 0) => `${ms.toFixed(ms < 1 ? 3 : 2)} ms`;

// Predicates and join conditions carry a number from the tree to the database step.
export function badge(number) {
  return el('span', 'badge', String(number));
}

export function linked(node, link) {
  if (link) node.dataset.link = String(link);
  return node;
}

function vectorText(vector) {
  return `[${vector.join(', ')}]`;
}

export function typeText(column) {
  return column.type === 'VECTOR' ? `VECTOR(${column.dimension})` : column.type;
}

export function cellText(value, type) {
  if (value === null) return { text: 'NULL', className: 'is-null' };
  if (Array.isArray(value)) return { text: vectorText(value), className: 'is-vector' };
  // Distinguish the TEXT value "NULL" from a NULL cell.
  if (type === 'TEXT' && value === 'NULL') return { text: '"NULL"', className: '' };
  return { text: String(value), className: type === 'INTEGER' ? 'is-number' : '' };
}

export function predicateText(predicate) {
  const { column, operator } = predicate;
  switch (predicate.kind) {
    case 'NullPredicate':
      return `${column} ${operator}`;
    case 'VectorPredicate': {
      const metric = predicate.metric === 'EUCLIDEAN' ? 'L2' : 'cosine';
      return `${metric}(${column}, ${vectorText(predicate.reference)}) ${operator} ${predicate.threshold}`;
    }
    case 'TextPredicate':
      return `${column} ${operator} '${predicate.value}'`;
    default:
      return `${column} ${operator} ${predicate.value}`;
  }
}

export function conditionText(condition) {
  return condition.kind === 'CosineWithin'
    ? `cosine(${condition.leftColumn}, ${condition.rightColumn}) <= ${condition.maxDistance}`
    : `${condition.leftColumn} = ${condition.rightColumn}`;
}
