// Every example runs against the tables created by sample.sql.
export const sampleTables = ['fruits', 'people'];

export const examples = [
  {
    id: 'nearest',
    label: 'Sweetest fruits',
    sql: `SELECT name
FROM fruits
ORDER BY L2_DISTANCE(taste, '[1,0]')
LIMIT 2;`,
  },
  {
    id: 'filter',
    label: 'Cheap and sweet',
    sql: `SELECT name, price
FROM fruits
WHERE price < 3
  AND L2_DISTANCE(taste, '[1,0]') < 0.5;`,
  },
  {
    id: 'recommend',
    label: 'Recommend',
    sql: `SELECT people.name, fruits.name
FROM people JOIN fruits
ON COSINE_DISTANCE(people.likes, fruits.taste) <= 0.1;`,
  },
  {
    id: 'insert',
    label: 'Add a fruit',
    sql: `INSERT INTO fruits
VALUES ('Watermelon', 2, '[0.95,0.05]');`,
  },
  {
    id: 'unsupported',
    label: 'Unsupported SQL',
    sql: 'SELECT COUNT(*) FROM fruits;',
  },
];
