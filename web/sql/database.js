import { badge, cellText, el, linked, note, plural, typeText } from './dom.js';

// What the last successful statement did to the stored rows, for the database panel.
export function effectOf(response) {
  if (!response?.ok) return null;
  const { plan } = response.trace;
  const { result } = response;
  switch (plan.kind) {
    case 'query':
    case 'nearest':
      return {
        kind: 'filter',
        table: plan.table,
        returned: new Set(result.rowIds),
        passing: (response.passingRowIds ?? []).map((ids) => new Set(ids)),
        ranks: plan.kind === 'nearest'
          ? new Map(result.rowIds.map((id, index) => [id, { rank: index + 1, distance: result.distances[index] }]))
          : null,
      };
    case 'join':
      return {
        kind: 'join',
        left: plan.leftTable,
        right: plan.rightTable,
        pairs: result.rows.map((row) => [row.leftRowId, row.rightRowId]),
      };
    case 'insert':
      return { kind: 'insert', table: plan.table, rowId: result.insertedRowId };
    case 'createTable':
      return { kind: 'create', table: plan.table };
    default:
      return null;
  }
}

// Name a row by its first TEXT value, so join partners read as words.
function rowLabel(table, rowId) {
  const row = table?.rows[table.rowIds.indexOf(rowId)];
  const text = table?.columns.findIndex((column) => column.type === 'TEXT');
  return row && text >= 0 && row[text] !== null ? row[text] : `RowId ${rowId}`;
}

function extraColumn(table, effect, catalog) {
  if (effect?.kind === 'filter' && effect.table === table.name) {
    const rowClass = (rowId) => (effect.returned.has(rowId) ? 'is-returned' : 'is-dimmed');
    const heading = [effect.passing.length ? 'Checks' : '', effect.ranks ? 'Rank' : ''].filter(Boolean).join(' and ');
    if (!heading) return { heading: null, cell: () => null, rowClass };
    const rank = (rowId) => {
      const entry = effect.ranks?.get(rowId);
      return entry ? el('span', 'rank', `#${entry.rank}`, el('span', 'rank-distance', entry.distance.toFixed(3))) : null;
    };
    return {
      rowClass,
      heading: el('th', 'effect', heading),
      cell: (rowId) => el('td', 'effect checks', ...effect.passing.map((ids, index) => {
        const passed = ids.has(rowId);
        return linked(el('span', `check ${passed ? 'is-pass' : 'is-fail'}`, badge(index + 1), passed ? '✓' : '✗'), index + 1);
      }), rank(rowId)),
    };
  }
  if (effect?.kind === 'join' && (effect.left === table.name || effect.right === table.name)) {
    const isLeft = effect.left === table.name;
    const other = catalog.find((entry) => entry.name === (isLeft ? effect.right : effect.left));
    const partners = (rowId) => effect.pairs.filter((pair) => pair[isLeft ? 0 : 1] === rowId)
      .map((pair) => rowLabel(other, pair[isLeft ? 1 : 0]));
    return {
      heading: el('th', 'effect', 'Matched with'),
      cell: (rowId) => el('td', 'effect', partners(rowId).join(', ')),
      rowClass: (rowId) => (partners(rowId).length ? 'is-returned' : 'is-dimmed'),
    };
  }
  if (effect?.kind === 'insert' && effect.table === table.name) {
    return {
      heading: el('th', 'effect', ''),
      cell: (rowId) => el('td', 'effect', rowId === effect.rowId ? el('span', 'pill', 'new row') : ''),
      rowClass: (rowId) => (rowId === effect.rowId ? 'is-new' : ''),
    };
  }
  return null;
}

function tableCard(table, effect, catalog) {
  const extra = extraColumn(table, effect, catalog);
  const isNew = effect?.kind === 'create' && effect.table === table.name;
  const head = el('tr', '', el('th', 'is-row-id', 'RowId'),
    ...table.columns.map((column) => el('th', column.type === 'INTEGER' ? 'is-number' : '',
      column.name, el('span', 'column-type', typeText(column)))),
    extra?.heading);
  const rows = table.rows.map((row, index) => {
    const rowId = table.rowIds[index];
    return el('tr', extra?.rowClass(rowId) ?? '', el('td', 'is-row-id', rowId),
      ...row.map((value, column) => {
        const cell = cellText(value, table.columns[column].type);
        return el('td', cell.className, cell.text);
      }),
      extra?.cell(rowId));
  });
  const more = table.rowCount > table.rows.length ? note(`Showing ${table.rows.length} of ${table.rowCount} rows.`) : null;
  return el('section', `table-card${extra || isNew ? ' is-active' : ''}`,
    el('div', 'table-title', el('h3', '', table.name), el('span', 'row-count', plural(table.rowCount, 'row')),
      isNew ? el('span', 'pill', 'new table') : null),
    table.rows.length
      ? el('div', 'table-scroll', el('table', 'grid', el('thead', '', head), el('tbody', '', ...rows)))
      : note('No rows yet.'),
    more);
}

export function renderDatabase(target, catalog, effect) {
  if (!catalog.length) {
    target.replaceChildren(note('No tables yet. Load the sample data to create fruits and people.'));
    return;
  }
  target.replaceChildren(...catalog.map((table) => tableCard(table, effect, catalog)));
}
