import { effectOf, renderDatabase } from './database.js';
import { el, note } from './dom.js';
import { attachEditor, keywords } from './editor.js';
import { examples, sampleTables } from './examples.js';
import { renderDatabaseStep, renderResult } from './result.js';
import { renderTree } from './tree.js';

const $ = (selector) => document.querySelector(selector);
const stages = ['parse', 'translate', 'execute'];
const stageHeads = Object.fromEntries(stages.map((stage) => [stage, $(`[data-stage="${stage}"]`)]));

let catalog = [];
let effect = null;
let busy = false;

const editor = attachEditor($('#sql'), $('#highlight'), {
  onRun: () => run(),
  onEdit: () => markExample(null),
});
const columnsOf = (table) => catalog.find((entry) => entry.name === table)?.columns ?? [];
const rowCountOf = (table) => catalog.find((entry) => entry.name === table)?.rowCount ?? 0;
const hasTable = (name) => catalog.some((table) => table.name === name);

function status(message, isError = false) {
  $('#status').textContent = message;
  $('#status').classList.toggle('is-error', isError);
}

function setBusy(value) {
  busy = value;
  for (const control of document.querySelectorAll('#run, #sample, .example')) control.disabled = value;
  $('#run-label').textContent = value ? 'Running' : 'Run';
}

async function request(path, sql) {
  const options = sql === undefined ? {} : {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ sql }),
  };
  const response = await fetch(path, options);
  const body = await response.json();
  if (!response.ok) throw new Error(body.error || `The server answered with HTTP ${response.status}.`);
  return body;
}

async function refreshCatalog() {
  const response = await request('/api/catalog');
  catalog = response.tables;
  $('#database-name').textContent = response.database.split(/[\\/]/).filter(Boolean).pop() ?? response.database;
  $('#database-name').title = response.database;
  $('#sample').hidden = false;
  $('#sample').textContent = sampleTables.some(hasTable) ? 'Reset sample data' : 'Load sample data';
  $('#sample').classList.toggle('is-first-step', !sampleTables.some(hasTable));
  renderDatabase($('#tables'), catalog, effect);
}

function showStages(response) {
  const trace = response.trace ?? {};
  const failedAt = response.ok ? stages.length : Math.max(0, stages.indexOf(trace.stage));
  stages.forEach((stage, index) => {
    stageHeads[stage].dataset.state = index < failedAt ? 'complete' : index === failedAt ? 'failed' : 'skipped';
  });
}

function show(response) {
  showStages(response);
  renderTree($('#tree'), response, columnsOf);
  // The catalog still holds the counts from before this statement ran.
  renderDatabaseStep($('#database-step'), response, { rowCountOf, columnsOf });
  status(renderResult($('#result'), response), !response.ok);
  effect = effectOf(response);
}

async function run(sql = editor.value) {
  if (busy) return;
  setBusy(true);
  status('Running');
  try {
    show(await request('/api/execute', sql));
    await refreshCatalog();
  } catch (error) {
    status(error.message, true);
  } finally {
    setBusy(false);
  }
}

// Drop only the sample tables, then rebuild them through the same SQL path.
async function loadSample() {
  setBusy(true);
  try {
    const script = await (await fetch('/sample.sql')).text();
    const statements = [
      ...sampleTables.filter(hasTable).map((table) => `DROP TABLE ${table};`),
      ...script.split('\n').map((line) => line.trim()).filter((line) => line && !line.startsWith('--')),
    ];
    for (const sql of statements) {
      const response = await request('/api/execute', sql);
      if (!response.ok) throw new Error(`Sample statement failed: ${sql} ${response.error}`);
    }
    effect = null;
    await refreshCatalog();
  } catch (error) {
    status(error.message, true);
    return;
  } finally {
    setBusy(false);
  }
  choose('nearest');
  await run();
}

function markExample(id) {
  for (const node of document.querySelectorAll('.example')) {
    node.setAttribute('aria-pressed', String(node.dataset.example === id));
  }
}

function choose(id) {
  editor.value = examples.find((example) => example.id === id).sql;
  markExample(id);
}

// Hovering a numbered predicate lights up its tree branch and its checks on the rows.
function linkHover() {
  let active = null;
  document.addEventListener('pointerover', (event) => {
    const link = event.target.closest?.('[data-link]')?.dataset.link ?? null;
    if (link === active) return;
    active = link;
    for (const node of document.querySelectorAll('[data-link]')) node.classList.toggle('is-linked', node.dataset.link === link);
  });
}

$('#examples').replaceChildren(...examples.map((example) => {
  const button = el('button', 'example', example.label);
  button.type = 'button';
  button.dataset.example = example.id;
  button.addEventListener('click', () => {
    choose(example.id);
    editor.focus();
  });
  return button;
}));
$('#tree').replaceChildren(note('Run a statement to see the tree Hyrise builds and what our adapter makes of it.'));
$('#result').replaceChildren(note('Rows or a confirmation appear here.'));
$('#run-shortcut').textContent = /Mac|iPhone|iPad/.test(navigator.platform) ? '⌘ Enter' : 'Ctrl Enter';
$('#run').addEventListener('click', () => run());
$('#sample').addEventListener('click', loadSample);
linkHover();
choose('nearest');
refreshCatalog()
  .then(() => status(sampleTables.every(hasTable) ? 'Ready' : 'Load the sample data to try the examples'))
  .catch((error) => status(error.message, true));
