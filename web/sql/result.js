import { cellText, code, conditionText, el, formatMs, note, plural, predicateText, typeText } from './dom.js';

const stages = ['parse', 'translate', 'execute'];
const stageNoun = { parse: 'parsing', translate: 'translation', execute: 'execution' };

const quoted = (text) => `"${text}"`;
const list = (items) => `[${items.join(', ')}]`;
const metricName = (metric) => (metric === 'EUCLIDEAN' ? 'L2' : 'cosine');

function literal(value, column) {
  if (value === null) return 'NULL';
  return column?.type === 'TEXT' ? `'${value}'` : cellText(value, column?.type).text;
}

function scanArguments(plan) {
  const args = [];
  if (plan.projection.length) args.push(`projection ${list(plan.projection)}`);
  if (plan.predicates.length) args.push(`predicates ${list(plan.predicates.map(predicateText))}`);
  return args;
}

// The DatabaseManager calls a plan makes, in order, written with their real arguments.
export function databaseCalls(plan, columnsOf) {
  switch (plan.kind) {
    case 'query': {
      const args = [`table ${quoted(plan.table)}`, ...scanArguments(plan)];
      if (plan.limit !== null) args.push(`limit ${plan.limit}`);
      if (plan.offset) args.push(`offset ${plan.offset}`);
      return [`db.select(${args.join(', ')})`];
    }
    case 'nearest':
      return [`db.nearestNeighbors(${[`table ${quoted(plan.table)}`, `column ${quoted(plan.column)}`,
        `vector ${cellText(plan.reference).text}`, metricName(plan.metric), `k = ${plan.k}`,
        ...scanArguments(plan)].join(', ')})`];
    case 'join':
      return [`left = db.select(table ${quoted(plan.leftTable)})`,
        `right = db.select(table ${quoted(plan.rightTable)})`,
        `innerJoin(left, right, ${conditionText(plan.condition)})`];
    case 'insert': {
      const columns = columnsOf(plan.table);
      return [`db.getSchema(${quoted(plan.table)})`,
        `db.insert(${quoted(plan.table)}, Row{${plan.row.map((value, index) => literal(value, columns[index])).join(', ')}})`];
    }
    case 'createTable':
      return [`db.createTable(${quoted(plan.table)}, Schema{${plan.columns.map((column) =>
        `${column.name} ${typeText(column)}${column.nullable ? '' : ' NOT NULL'}`).join(', ')}})`];
    default:
      return [`db.dropTable(${quoted(plan.table)})`];
  }
}

function checksPassed(passed, checks) {
  const which = checks === 1 ? 'the check' : checks === 2 ? 'both checks' : `all ${checks} checks`;
  return `${passed} passed ${which}`;
}

// What the calls did, using row counts from before the statement ran.
function effect(plan, result, rowCountOf) {
  const rows = (table) => `${plural(rowCountOf(table), 'row')} of ${table}`;
  switch (plan.kind) {
    case 'query':
      return plan.predicates.length
        ? `Checked all ${rows(plan.table)}; ${checksPassed(result.rows.length, plan.predicates.length)}.`
        : `Read ${plural(result.rows.length, 'row')} of ${plan.table} in stored order.`;
    case 'nearest': {
      const scope = plan.predicates.length ? `the matching ${rows(plan.table)}` : `all ${rows(plan.table)}`;
      const metric = plan.metric === 'EUCLIDEAN' ? 'L2' : 'cosine';
      const index = result.method === 'HNSW' ? ', using the HNSW index' : '';
      return `Ranked ${scope} by ${metric} distance and kept the closest ${plan.k}${index}.`;
    }
    case 'join': {
      const left = rowCountOf(plan.leftTable);
      const right = rowCountOf(plan.rightTable);
      const rule = plan.condition.kind === 'CosineWithin'
        ? `are within cosine distance ${plan.condition.maxDistance}`
        : `have equal ${plan.condition.leftColumn}`;
      return `Compared ${left} ${plan.leftTable} × ${right} ${plan.rightTable} = ${left * right} pairs; `
        + `${result.rows.length} ${rule}.`;
    }
    case 'insert':
      return `Saved to tables/${plan.table}.csv as RowId ${result.insertedRowId}.`;
    case 'createTable':
      return `Wrote a schema file and an empty row file for ${plan.table}.`;
    default:
      return `Removed ${plan.table} and its files.`;
  }
}

// Step 3: the database calls with their real arguments, and what they did.
export function renderDatabaseStep(target, response, { rowCountOf, columnsOf }) {
  const trace = response.trace ?? {};
  const parts = [];
  if (trace.plan && (response.ok || trace.stage === 'execute')) {
    const calls = databaseCalls(trace.plan, columnsOf).slice(0, trace.apiCalls.length);
    parts.push(el('div', 'call-lines', ...calls.map((line) => code(line))));
    parts.push(response.ok
      ? el('p', 'effect', effect(trace.plan, response.result, rowCountOf))
      : el('p', 'effect is-error', 'The database refused the last call.'));
  } else {
    parts.push(el('p', 'effect muted', trace.stage === 'parse'
      ? 'Not called, because Hyrise could not parse the statement.'
      : 'Not called, because our adapter rejected the statement.'));
  }
  target.replaceChildren(...parts);
}

function commandMessage(result) {
  if (result.command === 'INSERT') return `Inserted a row into ${result.table} with RowId ${result.insertedRowId}.`;
  if (result.command === 'CREATE TABLE') return `Created table ${result.table}.`;
  return `Dropped table ${result.table}.`;
}

// Fill the result area and return the short summary shown beside its heading.
export function renderResult(target, response) {
  const trace = response.trace ?? {};
  if (!response.ok) {
    target.replaceChildren(el('p', 'error-box', response.error));
    return `Stopped during ${stageNoun[trace.stage] ?? 'the request'}`;
  }
  const time = formatMs(stages.reduce((sum, stage) => sum + (trace[`${stage}Ms`] ?? 0), 0));
  const { result } = response;
  if (result.kind === 'command') {
    target.replaceChildren(el('p', 'command-result', commandMessage(result)));
    return `Finished in ${time}`;
  }
  const rows = result.kind === 'join' ? result.rows.map((row) => row.values) : result.rows;
  const nearest = result.kind === 'nearest';
  const method = nearest ? (result.method === 'HNSW' ? ' using the HNSW index' : ' by an exact scan') : '';
  if (!rows.length) {
    target.replaceChildren(note('No rows matched.'));
    return `0 rows in ${time}${method}`;
  }
  const head = el('tr', '', ...result.columns.map((column) => el('th', column.type === 'INTEGER' ? 'is-number' : '', column.name)),
    nearest ? el('th', 'is-number', 'distance') : null);
  const body = rows.map((row, rowIndex) => el('tr', '', ...row.map((value, index) => {
    const cell = cellText(value, result.columns[index].type);
    return el('td', cell.className, cell.text);
  }), nearest ? el('td', 'is-number', result.distances[rowIndex].toFixed(3)) : null));
  target.replaceChildren(el('div', 'table-scroll', el('table', 'grid', el('thead', '', head), el('tbody', '', ...body))));
  return `${plural(rows.length, 'row')} in ${time}${method}`;
}
