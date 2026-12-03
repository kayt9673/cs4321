import { badge, cellText, code, conditionText, el, note, predicateText, typeText } from './dom.js';

const maxInlineChildren = 6;
const unsupportedPrefix = 'Unsupported SQL feature: ';

const child = (node, name) => node?.children.find((item) => item.name === name);

// The parts a Query and a NearestNeighborQuery share. This mirrors translate.cpp:
// AND nodes are flattened left to right, and every other WHERE branch is one predicate.
function annotateScan(ast, plan, set) {
  set(child(ast, 'Projection'), {
    text: plan.projection.length ? `projection = {${plan.projection.join(', ')}}` : 'projection = {}',
    tag: plan.projection.length ? '' : 'every column',
  });
  set(child(ast, 'FROM'), { text: `table = ${plan.table}` });
  const where = child(ast, 'WHERE');
  set(where, { prose: `predicates: ${plan.predicates.length}, checked in this order` });
  let next = 0;
  const visit = (node) => {
    if (node.name === 'Operator' && node.detail === 'AND') {
      set(node, { flattened: true });
      node.children.forEach(visit);
      return;
    }
    const predicate = plan.predicates[next];
    next += 1;
    if (predicate) set(node, { link: next, text: predicateText(predicate) });
  };
  where?.children.forEach(visit);
}

// Record what the adapter built from each AST node.
function annotate(ast, plan, columnsOf) {
  const notes = new Map();
  const set = (node, annotation) => {
    if (node) notes.set(node, annotation);
  };
  switch (plan?.kind) {
    case 'query':
      set(ast, { type: 'Query' });
      annotateScan(ast, plan, set);
      set(child(ast, 'LIMIT'), { text: `limit = ${plan.limit}` });
      set(child(ast, 'OFFSET'), { text: `offset = ${plan.offset}` });
      break;
    case 'nearest':
      set(ast, { type: 'NearestNeighborQuery' });
      annotateScan(ast, plan, set);
      set(child(ast, 'ORDER BY'), { text: `column = ${plan.column}, referenceVector = ${cellText(plan.reference).text}` });
      set(child(ast, 'LIMIT'), { text: `k = ${plan.k}` });
      break;
    case 'join': {
      set(ast, { type: 'SqlJoin' });
      set(child(ast, 'Projection'), {
        text: `projection = {${plan.projection.map((ref) => `${ref.table}.${ref.column}`).join(', ')}}`,
      });
      const join = child(child(ast, 'FROM'), 'JOIN');
      set(join, { prose: 'one scan of each table, then innerJoin()' });
      set(child(join, 'Left table'), { text: `leftTable = ${plan.leftTable}` });
      set(child(join, 'Right table'), { text: `rightTable = ${plan.rightTable}` });
      set(child(join, 'ON')?.children[0], { link: 1, text: conditionText(plan.condition) });
      break;
    }
    case 'createTable': {
      set(ast, { type: 'SqlCreateTable', text: `table = ${plan.table}` });
      ast.children.filter((node) => node.name === 'Column definition').forEach((node, index) => {
        const column = plan.columns[index];
        set(node, { text: `Column{${column.name}, ${typeText(column)}, ${column.nullable ? 'nullable' : 'NOT NULL'}}` });
      });
      break;
    }
    case 'insert': {
      set(ast, { type: 'SqlInsert', text: `table = ${plan.table}` });
      const columns = columnsOf(plan.table);
      const targets = ast.children.filter((node) => node.name === 'Target column').map((node) => node.detail);
      ast.children.filter((node) => node.name !== 'Target column').forEach((node, index) => {
        const position = columns.findIndex((column) => column.name === (targets[index] ?? columns[index]?.name));
        const column = columns[position];
        if (column) {
          const value = plan.row[position];
          const shown = column.type === 'TEXT' && value !== null ? `'${value}'` : cellText(value, column.type).text;
          set(node, { text: `${column.name} = ${shown}`, tag: typeText(column) });
        }
      });
      break;
    }
    case 'dropTable':
      set(ast, { type: 'SqlDropTable', text: `table = ${plan.table}` });
      break;
    default:
      break;
  }
  return notes;
}

// Point at the node an "Unsupported SQL feature" error names, such as ORDER BY.
function rejectedNode(ast, error) {
  if (!error?.startsWith(unsupportedPrefix)) return null;
  const feature = error.slice(unsupportedPrefix.length);
  const mentions = (text) => /[A-Za-z]{2}/.test(text ?? '')
    && new RegExp(`\\b${text.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}\\b`).test(feature);
  const search = (node) => (mentions(node.name) || mentions(node.detail)
    ? node : node.children.map(search).find(Boolean) ?? null);
  return search(ast);
}

// Values become chips; leaf clauses such as `FROM articles` keep the label style.
const isValue = (node) => !node.children.length
  && (node.name.endsWith('literal') || ['Column reference', 'Star', 'Type', 'Nullable'].includes(node.name));

function leafChip(node) {
  const literal = node.name.endsWith('literal');
  let text = [node.name, node.detail].filter(Boolean).join(' ');
  if (node.name === 'Column reference' || node.name === 'Type' || (literal && node.name !== 'String literal')) text = node.detail;
  if (node.name === 'String literal') text = `'${node.detail}'`;
  if (node.name === 'NULL literal') text = 'NULL';
  if (node.name === 'Star') text = '*';
  if (node.name === 'Nullable') text = node.detail === 'true' ? 'NULL' : 'NOT NULL';
  const kind = node.name === 'Column reference' || node.name === 'Star' ? ' is-column' : literal ? ' is-literal' : '';
  const chip = el('span', `chip${kind}${node.extension ? ' is-extension' : ''}`, text,
    node.extension ? el('span', 'extension-tag', 'our grammar patch') : null);
  chip.title = node.name;
  return chip;
}

function branchLabel(node) {
  const operator = node.name === 'Operator' || node.name === 'Function call';
  const label = el('span', operator ? 'node-label is-operator' : 'node-label', operator ? node.detail : node.name,
    !operator && node.detail ? el('span', 'node-detail', node.detail) : null);
  label.title = node.name;
  return label;
}

function noteContent(annotation, rejection) {
  if (rejection) return [el('span', 'rejection', rejection)];
  if (!annotation) return [];
  if (annotation.flattened) return [el('span', 'flattened', 'flattened into the predicate list')];
  if (annotation.type) return [el('strong', 'plan-type', annotation.type), annotation.text ? code(annotation.text) : null];
  return [
    annotation.link ? badge(annotation.link) : null,
    annotation.prose ? el('span', 'prose', annotation.prose) : code(annotation.text),
    annotation.tag ? el('span', 'tag', annotation.tag) : null,
  ];
}

function treeRow(node, guides, label, chips, context) {
  const annotation = context.notes.get(node);
  const rejected = context.rejected === node;
  const row = el('div', 'tree-row',
    el('div', 'tree-node', guides.length ? el('span', 'guides', ...guides.map((kind) => el('span', `guide is-${kind}`))) : null,
      el('div', 'node-content', label, ...chips)),
    el('div', 'tree-note', ...noteContent(annotation, rejected ? context.error : null)));
  if (rejected) row.classList.add('is-rejected');
  else if (annotation?.flattened) row.classList.add('is-flattened');
  else if (annotation && !annotation.type) row.classList.add('is-mapped');
  if (annotation?.link) row.dataset.link = String(annotation.link);
  return row;
}

// Each ancestor contributes a pipe until its last child; the node itself gets a tee or an elbow.
// Leaf children that carry no annotation of their own sit on their parent's line.
function treeRows(node, context, ancestors = [], isLast = true, isRoot = true) {
  const guides = isRoot ? [] : [...ancestors.map((last) => (last ? 'blank' : 'pipe')), isLast ? 'elbow' : 'tee'];
  const childAncestors = isRoot ? [] : [...ancestors, isLast];
  const inline = node.children.length > 0 && node.children.length <= maxInlineChildren
    && node.children.every((item) => isValue(item) && !context.notes.has(item));
  const label = isValue(node) ? leafChip(node) : branchLabel(node);
  const rows = [treeRow(node, guides, label, inline ? node.children.map(leafChip) : [], context)];
  if (!inline) {
    node.children.forEach((item, index) => {
      rows.push(...treeRows(item, context, childAncestors, index === node.children.length - 1, false));
    });
  }
  return rows;
}

export function renderTree(target, response, columnsOf) {
  const trace = response.trace ?? {};
  if (!trace.ast?.name) {
    target.replaceChildren(el('div', 'tree-failure', el('p', 'error-box', response.error ?? 'No syntax tree was produced.'),
      note('Hyrise stops at the first token that does not fit its grammar, so there is no tree for our adapter to read.')));
    return;
  }
  const failed = !response.ok && trace.stage === 'translate';
  const reason = response.error?.startsWith(unsupportedPrefix)
    ? `Not supported by our adapter: ${response.error.slice(unsupportedPrefix.length)}`
    : `Our adapter stopped here: ${response.error}`;
  const context = {
    notes: annotate(trace.ast, trace.plan, columnsOf),
    rejected: failed ? rejectedNode(trace.ast, response.error) : null,
    error: reason,
  };
  const rows = treeRows(trace.ast, context);
  if (failed && !context.rejected) {
    rows.unshift(el('div', 'tree-row is-rejected', el('div', 'tree-node'),
      el('div', 'tree-note', el('span', 'rejection', reason))));
  }
  target.replaceChildren(...rows);
}
