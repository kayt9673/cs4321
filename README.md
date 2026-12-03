# Vector-Relational Database

A persistent C++20 database for tables that combine relational values and vector
embeddings. It supports exact filtering, exact nearest-neighbor search, and
approximate nearest-neighbor search through HNSW indexes.

Use the C++ API for queries and index management, or the CLI for basic table and
row operations. Data is stored locally as CSV; no database server is required.

## Current capabilities

| Area | Supported today |
| --- | --- |
| Tables | Create, list, inspect, and drop tables; persist schemas across restarts |
| Data types | `INTEGER` (`int64_t`), `TEXT` (`std::string`), and fixed-dimension `VECTOR(n)` (`std::vector<float>`) |
| Rows | Insert, read, replace, and delete rows using persistent internal `RowId`s |
| NULL values | Nullable columns, explicit NOT NULL constraints, `isNull`, and `isNotNull` |
| Filtering | Integer comparisons, text equality/inequality, and vector-distance comparisons, combined with AND |
| Scan queries | Column projection, offset, and limit; bounded batches and optional parallel filtering that preserves table order |
| Vector search | Euclidean and cosine distance; exact top-k search and optional HNSW acceleration |
| Vector indexes | Create, list, and drop indexes; persisted definitions and automatic rebuilding after writes |
| Joins | Two-table inner joins on INTEGER or TEXT equality, or on cosine distance |
| SQL (optional) | A Hyrise-parsed subset: SELECT with WHERE/LIMIT/OFFSET, top-k `ORDER BY` a distance, one INNER JOIN, CREATE TABLE, INSERT, DROP TABLE |
| Tools | CLI, C++ demo, synthetic database generator, query benchmarks, CTest suite, and a local web demo |

Tables can contain multiple vector columns with different dimensions. Rows are
validated against their schemas. A user-defined column named `id` is independent
of the internal `RowId` returned by inserts.

## Build and test

Requirements: CMake 3.16 or newer and a C++20 compiler with thread support.
Python 3 is optional for the generator and Python-based tests. hnswlib v0.8.0
headers are vendored in the repository; builds do not download dependencies.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

Use Debug when running tests: the suite uses C++ assertions. With a single-config
generator, executables are under `build/`. With a multi-config generator such as
Visual Studio, use `build/Debug/` and the `.exe` suffix on Windows.

The SQL frontend is off by default. `-DVRDB_ENABLE_SQL=ON` downloads the pinned
Hyrise SQL parser on the first configure and needs Git, Bison >= 3.0, and Flex >=
2.6; see [Hyrise integration](third_party/hyrise/README.md) for offline builds.

| Build target | Purpose |
| --- | --- |
| `vrdb` | Database library to link into C++ applications |
| `vrdb_cli` | Command-line table and row operations |
| `vrdb_demo` | Standalone C++ API example |
| `vrdb_query_benchmark` | Sequential versus parallel scan benchmark |
| `vrdb_hnsw_benchmark` | Exact versus HNSW top-k benchmark |
| `vrdb_sql`, `vrdb_sql_trace` | Optional SQL frontend and its JSON trace tool, built with `-DVRDB_ENABLE_SQL=ON` |

## CLI quick start

The examples below use the single-config executable path. Each command opens the
same database directory and persists its changes.

```sh
./build/vrdb_cli ./example_db init
./build/vrdb_cli ./example_db create documents title:TEXT 'embedding:VECTOR(3)'
./build/vrdb_cli ./example_db insert documents 'vector databases' '[0.1,0.2,0.3]'
./build/vrdb_cli ./example_db list
./build/vrdb_cli ./example_db describe documents
./build/vrdb_cli ./example_db select documents
./build/vrdb_cli ./example_db update documents 1 'updated title' '[0.2,0.1,0.3]'
./build/vrdb_cli ./example_db select documents --csv
./build/vrdb_cli ./example_db delete documents 1
```

`insert` prints the allocated `RowId`; use that value for `update` and `delete`
(the example assumes the first insert into a new table returns `1`). Updates
replace the entire row, with values supplied in schema order.

`select` displays rows in a bordered table. `select --csv` exports rows with their
IDs and NULL bitmap, without table decoration. Schema metadata is stored
separately and is not included in the export.

Columns allow NULL by default. Append `:NOT_NULL` to disallow it, for example
`title:TEXT:NOT_NULL`. Supply `'\N'` as a value for NULL; `'\\N'` in a TEXT
column stores the literal text `\N`. Quote these arguments in PowerShell or a
POSIX shell. Empty text and the word `NULL` are ordinary text values.

The CLI currently exposes `init`, `list`, `describe`, `create`, `insert`, `update`,
`delete`, and full-table `select`. Rich filtering, nearest-neighbor search,
table dropping, and index management are available through the C++ API.
SQL-enabled builds add `vrdb_cli <dir> sql '<statement>' [--csv]`.

## C++ queries and vector search

Link your application to the `vrdb` CMake target and include
`db/database_manager.hpp`. This example creates a table, filters rows, and
searches an embedding column:

```cpp
#include "db/database_manager.hpp"

#include <cstdint>
#include <string>
#include <vector>

int main() {
    using namespace vrdb;

    DatabaseManager db{"./cpp_example_db"};
    if (!db.hasTable("documents")) {
        db.createTable("documents", Schema{{
            Column{"title", DataType::TEXT, 0, false},
            Column{"year", DataType::INTEGER},
            Column{"embedding", DataType::VECTOR, 3}
        }});
        db.insert("documents", Row{{
            std::string{"vector databases"}, std::int64_t{2026},
            std::vector<float>{0.1F, 0.2F, 0.3F}
        }});
        db.createVectorIndex({"documents_embedding", "documents", "embedding",
                              DistanceMetric::COSINE});
    }

    Query scan{};
    scan.table = "documents";
    scan.projection = {"title", "year"};
    scan.predicates = {
        integerComparison("year", ComparisonOperator::GREATER_THAN_OR_EQUAL, 2020),
        vectorDistance("embedding", DistanceMetric::COSINE,
                       {0.2F, 0.1F, 0.3F}, ComparisonOperator::LESS_THAN, 0.25)
    };
    scan.limit = 10;
    auto matches = db.select(scan);

    NearestNeighborQuery nearest{"documents", "embedding", {0.2F, 0.1F, 0.3F},
                                 DistanceMetric::COSINE, 10};
    nearest.projection = {"title"};
    auto neighbors = db.nearestNeighbors(nearest);
}
```

### Exact scans

`select` returns a `QueryResult` containing a schema, rows, and positionally
aligned `rowIds`. Empty projection selects all columns. Predicates use AND;
offset and limit apply to matching rows in table order. Use
`db.select(scan, QueryExecutionOptions{1})` for sequential execution, or the
default options for a hardware-based worker count.

Use `nullCell()` to construct NULL values. Typed comparisons against NULL,
including inequality and vector-distance comparisons, do not match. Explicit
`isNull("column")` and `isNotNull("column")` predicates work on every type.

### Nearest-neighbor search

`nearestNeighbors` returns up to `k` rows ordered by ascending distance, with
RowId used to break ties among retrieved candidates. Its result contains:

- `result`: the projected `QueryResult`, including RowIds.
- `distances`: positionally aligned `double` distances in the selected metric.
- `method`: `NearestNeighborMethod::EXACT` or `NearestNeighborMethod::HNSW`.

| Query configuration | Execution |
| --- | --- |
| `AUTO`, no predicates, matching index | Approximate HNSW search |
| `AUTO`, no matching index | Exact top-k scan |
| Any predicates | Exact top-k scan over matching rows |
| `NearestNeighborMode::EXACT` | Exact top-k scan |

Set `nearest.mode = NearestNeighborMode::EXACT` to force exact results. Add
existing predicates to `nearest.predicates` to search only matching rows. NULL
vectors are skipped. Search vectors require finite coordinates and matching
dimensions; cosine distance also requires nonzero vectors.

Index names are database-unique. Each `(table, column, metric)` can have one
index; use `listVectorIndexes()` and `dropVectorIndex(name)` to manage them.
Definitions persist across restarts. Graphs build on first use and rebuild on
the next eligible search after a write. HNSW does not accelerate `select`.

See the [HNSW guide](docs/hnsw.md) for tuning, validation, index lifecycle, and
recall tests.

### Joins

`innerJoin` in `query/join.hpp` takes two `QueryResult` values, usually two
full-table `select` calls that include the key columns, and returns
`JoinMatch` indexes into their rows in left-row, then right-row order.

```cpp
auto sameTopic = innerJoin(left, right, EqualJoin{"topic", "topic"});
auto similar = innerJoin(left, right, CosineWithin{"embedding", "embedding", 0.2});
```

Equality compares two INTEGER or two TEXT columns. `CosineWithin` requires vector
columns of equal dimension and reports each matched pair's distance. NULL keys
never match. The join is a nested loop and does not use vector indexes.

## Optional SQL frontend and web demo

`SqlFrontend` parses one statement with Hyrise, translates the supported subset
into the existing API inputs, and calls `DatabaseManager`. The core library does
not depend on Hyrise. `VECTOR(n)` is a small grammar patch, not text substitution.

```sh
./build/vrdb_cli ./sql_demo sql 'CREATE TABLE fruits (name TEXT, price INTEGER, taste VECTOR(2));'
./build/vrdb_cli ./sql_demo sql "INSERT INTO fruits VALUES ('Mango', 4, '[1,0]');"
./build/vrdb_cli ./sql_demo sql \
  "SELECT name FROM fruits WHERE price < 5 AND L2_DISTANCE(taste, '[1,0]') < 0.5;"
./build/vrdb_cli ./sql_demo sql \
  "SELECT name FROM fruits ORDER BY L2_DISTANCE(taste, '[1,0]') LIMIT 2;"
```

- `SELECT *` or named columns from one table, with AND-combined integer/text
  comparisons, `IS [NOT] NULL`, `L2_DISTANCE`/`COSINE_DISTANCE(column, '[...]')`
  compared with a threshold, `LIMIT`, and `OFFSET`.
- `ORDER BY L2_DISTANCE|COSINE_DISTANCE(column, '[...]') LIMIT k`, optionally
  after WHERE, becomes a `nearestNeighbors` call that returns the top k rows and
  their distances. Without WHERE, an existing vector index is used automatically.
- One `INNER JOIN ... ON` with `table.column` projections, on equality or
  `COSINE_DISTANCE(a.col, b.col) <= threshold`.
- `CREATE TABLE` with INT/INTEGER/BIGINT, TEXT, VECTOR(n), and NULL/NOT NULL;
  single-row `INSERT ... VALUES`; plain `DROP TABLE`.

Everything else, such as OR, ORDER BY anything but a distance, aggregates like
COUNT, GROUP BY, subqueries, UPDATE, DELETE, and CREATE INDEX, is rejected before
any mutation. Vector indexes are created through the C++ API. Keywords
are case-insensitive; double-quote keyword identifiers such as `"year"`.

The web demo shows one statement end to end: the stored tables on the left, and
on the right the Hyrise syntax tree, what our adapter builds from each branch,
the `DatabaseManager` calls with their real arguments, and the result. Per-row checks are recomputed by
rerunning each predicate as its own `select`.

```sh
python3 tools/sql_lab.py --trace ./build/vrdb_sql_trace --database ./data/sql_lab
```

Open http://127.0.0.1:8080 and click **Load sample data** to create the small
`fruits` and `people` tables from `web/sql/sample.sql`; taste vectors are
`[sweet, sour]`. **Reset sample data** rebuilds only those two tables. The server listens only on
loopback and handles one request at a time; it is a local demo tool.

## Storage and architecture

```text
my_database/
|-- catalogs/
|   `-- documents.csv       # Table schema
|-- tables/
|   |-- documents.csv       # Rows, internal IDs, and NULL bitmap
|   `-- documents.nextid    # Persistent RowId allocation counter
`-- indexes/               # Created when an index is defined
    `-- documents_embedding.csv
```

Catalog files determine which tables exist. Row-oriented CSV preserves text
containing commas, quotes, and newlines, and round-trips float vector values.
The ID counter prevents ID reuse after deletion. Only index definitions are
stored on disk; HNSW graphs and row caches are held in memory.

| Component | Responsibility |
| --- | --- |
| `DatabaseManager` | Public table, row, query, and index APIs |
| `Catalog` and logical types | Table metadata and schema/row validation |
| `FileStorageEngine` | Filesystem operations, row mutations, and table cursors |
| `CsvFormat` and `IndexFormat` | Stream encoding for data and metadata |
| `Page` and `QueryExecutor` | Bounded row batches, predicate evaluation, and projection |
| `IndexManager` and `VectorIndex` | Index lifecycle, shared row caches, and an interchangeable HNSW adapter |
| `innerJoin` | Nested-loop equality and cosine joins over two query results |
| `SqlFrontend` (optional) | Hyrise parsing, translation of the supported subset, and public API calls |

API failures use `DatabaseError` and its `SchemaError`, `StorageError`, and
`QueryError` subclasses. Table, column, and index names are case-sensitive;
table and index names must be valid identifiers containing letters, digits, and
underscores, with no leading digit.

## Benchmarks and sample data

Use an optimized build for timing:

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --config Release
./build-release/vrdb_query_benchmark 30000 256 3 8
./build-release/vrdb_hnsw_benchmark 10000 16 100 50
```

For multi-config generators, use `build-release/Release/`. The scan benchmark
compares sequential and parallel filtering. The HNSW benchmark reports cold
build time plus the first query, warm search latency, exact scan latency,
recall@10, and resident memory where supported. Timing results depend on the
machine and dataset.

Generate a separate synthetic database with Python:

```sh
python scripts/generate_database.py 0.01 --output ./data/sample
```

The size is in decimal GB and applies to the table CSV. The generator refuses
to overwrite an existing destination. Its repeated embeddings make it useful
for storage and scan workloads; use the HNSW benchmark for similarity testing.

## Current limitations

- SQL covers only the subset above. No interactive REPL, outer joins,
  aggregation, schema alteration, relational indexes, or general-purpose sorting API.
- No transactions or write-ahead log. Updates and deletes rewrite the table
  CSV; inserts also read the existing table. CSV storage favors inspectability
  over write throughput and random access.
- HNSW search is approximate. Filtered nearest-neighbor queries currently use
  exact scans, and writes invalidate graphs rather than updating them incrementally.
- Indexed tables must fit in memory: indexes share a full-row cache per table,
  and each built graph also stores its vectors and links. There is no cache eviction.
- Database operations must be externally serialized. Internal parallel scan
  workers do not provide concurrency control for simultaneous API calls,
  database owners, or external file edits.

## Further documentation

- [Storage format](docs/storage-format.md): CSV layouts, NULL encoding, and legacy compatibility.
- [HNSW guide](docs/hnsw.md): vector-search behavior, tuning, persistence, and benchmarks.
- [High-level proposal](docs/high-level-proposal.md): original project goals and future direction.
- [Milestone 1 proposal](docs/milestone1-design-proposal.md): initial module and API design.
- [Roadmap](docs/roadmap.md): project checklist; some status entries predate current capabilities.
