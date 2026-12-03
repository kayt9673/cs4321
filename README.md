# Vector-Relational Database 

**An embedded database written in C++20 that combines relational query processing with vector similarity search.**

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C)
![CMake](https://img.shields.io/badge/CMake-3.16%2B-064F8C)
![HNSW](https://img.shields.io/badge/HNSW-hnswlib%200.8.0-6A4192)

CS 5/4321: Practicum in Database Systems, Fall 2026

**Team Members:** Yushu He, Alan de Mersseman, Pradhi Pakkerakari, Joshua Soo, Katie Xiao

## Overview

The goal of this project is to build a database that supports both traditional relational operations and vector similarity search within the same system. Rather than storing relational data and vector embeddings in separate databases, we allow both to exist within the same table and be queried together.

We implemented the database from the ground up in C++20, including persistent storage, schema validation, parallel query execution, and vector indexing through HNSW. We also implemented an optional SQL frontend that translates SQL statements into calls to our existing database API.

The database runs entirely in-process and stores its data locally, so no external database server is required.

## Example query

Suppose we have a table of documents containing their titles, categories, publication years, and vector embeddings. We can retrieve the five most similar documents within a particular category while also restricting their publication year:

```sql
SELECT title, published
FROM documents
WHERE category = 'systems' AND published >= 2024
ORDER BY COSINE_DISTANCE(embedding, '[0.8,0.1,0.1]')
LIMIT 5;
```

This query combines traditional relational filtering with nearest-neighbor search. The example uses a three-dimensional vector for simplicity, but the database supports vectors of arbitrary fixed dimensionality.

Currently, queries that combine relational predicates with nearest-neighbor search are executed exactly. When no predicates are specified and a corresponding HNSW index exists, the database can instead perform approximate nearest-neighbor search.

## Key features

- **Relational operations:** Typed tables, row insertion, updates, deletion, projection, filtering, NULL handling, and inner joins.
- **Vector similarity search:** Fixed-dimensional vectors, Euclidean and cosine distance, exact top-k search, and approximate nearest-neighbor search using HNSW.
- **Parallel query execution:** Tables are processed in bounded batches, with predicate evaluation distributed across a configurable number of worker threads. Results preserve table order.
- **Persistent storage:** Table schemas, rows, internal row identifiers, and vector index definitions persist across database restarts.
- **Similarity joins:** In addition to equality joins on integer and text columns, we support joins between vector columns based on a cosine distance threshold.
- **Multiple interfaces:** The database can be accessed through the native C++ API, CLI, or optional SQL frontend. We also provide an interactive web interface for visualizing SQL execution.

## Architecture

```mermaid
flowchart LR
    CPP["C++ application"] --> DB["DatabaseManager"]
    CLI["CLI"] --> DB
    CLI -->|"SQL enabled"| SQL["Hyrise parser + SQL adapter"]
    LAB["SQL Lab browser"] --> SERVER["Python HTTP server + trace tool"]
    SERVER --> SQL
    SQL --> DB
    SQL --> JOIN["innerJoin"]
    DB --> CAT["Catalog + schema validation"]
    DB --> SCAN["Scan workers + QueryExecutor"]
    DB --> IDX["IndexManager"]
    DB --> STORE["FileStorageEngine"]
    CAT --> STORE
    STORE -->|"bounded Pages"| SCAN
    IDX -->|"load table cache"| STORE
    IDX --> HNSW["HnswVectorIndex / hnswlib"]
    STORE --> FILES[("CSV data + metadata")]
```

The database is organized around the `DatabaseManager`, which provides the primary interface for interacting with the system and coordinates the underlying storage, catalog, query, and indexing components.

The `QueryExecutor` is responsible for predicate validation, filtering, and projection. During a scan, the `DatabaseManager` distributes batches of rows across worker threads and collects their results in the original table order. This allows us to parallelize query execution while preserving consistent behavior when applying offsets and limits.

The SQL frontend is implemented separately from the core database library. We use the Hyrise SQL parser to generate a syntax tree, which is then translated into operations supported by our C++ API. Joins are implemented using a nested-loop algorithm over the results of two table scans.

### Vector query execution

```mermaid
flowchart LR
    Q["Nearest-neighbor query"] --> CHECK{"AUTO, no predicates,<br/>matching index?"}
    CHECK -->|"Yes"| H["HNSW candidate search"]
    CHECK -->|"No"| E["Exact scan + top-k heap"]
    H --> R["Rank by distance, then RowId"]
    E --> R
```

We support two approaches to nearest-neighbor search: an exact scan using a top-*k* heap and approximate search using HNSW.

The database automatically selects between these approaches based on the query and the availability of a matching index. If the query contains relational predicates, or if no suitable index exists, we fall back to an exact scan.

Vector indexes are defined over a specific table, column, and distance metric. They can be created through `DatabaseManager::createVectorIndex`, but are not currently exposed through SQL.

We persist index definitions rather than the HNSW graphs themselves. Graphs are constructed lazily when first queried. Any subsequent modification to the underlying table invalidates its graphs and row cache, which are rebuilt on the next eligible query.

The default HNSW parameters are:
| Parameter        | Default |
| ---------------- | ------: |
| `M`              |      16 |
| `efConstruction` |     200 |
| `efSearch`       |      50 |
| Random seed      |     100 |

Both search methods rank their results by distance, using the internal RowId to break ties. For HNSW, this ordering applies only to the retrieved candidates. Exact search can be explicitly requested through `NearestNeighborMode::EXACT`.

### Storage model

We use a file-based storage engine with CSV as the underlying storage format. Each database is represented by a directory with the following structure:

```text
database/
├── catalogs/
│   └── <table>.csv
├── tables/
│   ├── <table>.csv
│   └── <table>.nextid
└── indexes/
    └── <name>.csv
```

The catalog stores table schemas, while the table files store the actual rows. Each row is assigned an internal 64-bit RowId that persists across restarts and is never reused after deletion.

Our CSV implementation supports quoted text, embedded newlines, and round-trip floating-point precision. A separate `NULL` bitmap allows us to distinguish NULL values from empty strings.

Vector index definitions are stored on disk, while the HNSW graphs and shared row caches are maintained in memory.

## Getting Started

### Requirements

- CMake 3.16 or later
- A C++20 compiler with thread support
- Python 3 for SQL Lab, synthetic data generation, and Python integration tests
- Git, Bison 3.0+, Flex 2.6+, and their required runtime tools (including `m4`) for SQL-enabled builds

The core database uses vendored hnswlib headers and does not require any external downloads.

Enabling SQL requires downloading a pinned revision of the Hyrise SQL parser during the initial CMake configuration. We apply local grammar and lexer modifications to support the `VECTOR(n)` data type.

For offline SQL builds, specify a local, unmodified copy of the pinned parser using `-DFETCHCONTENT_SOURCE_DIR_HYRISE=/path/to/unmodified/sql-parser`. The required revision is specified in [cmake/HyriseSqlParser.cmake](cmake/HyriseSqlParser.cmake).

### Building the Database

```sh
cmake -S . -B build/core -DCMAKE_BUILD_TYPE=Debug
cmake --build build/core --config Debug --parallel
ctest --test-dir build/core -C Debug --output-on-failure
```

Use a Debug build when running tests, as the C++ test suite relies on assertions.

### Using the CLI

The following example creates a table containing relational columns and a three-dimensional vector column, inserts a row, and retrieves the contents of the table.

Use a new database directory when running this example.

```sh
./build/core/vrdb_cli ./data/quickstart create documents title:TEXT category:TEXT published:INTEGER 'embedding:VECTOR(3)'

./build/core/vrdb_cli ./data/quickstart insert documents 'Vector search' systems 2026 '[0.8,0.1,0.1]'

./build/core/vrdb_cli ./data/quickstart select documents
```

The CLI also supports `init`, `list`, `describe`, `update`, `delete`, and `select --csv`.

Updates and deletions use the internal RowId returned when inserting a row. Updates replace the entire row, with values specified in schema order. Columns are nullable by default; append `:NOT_NULL` to a column definition to require a value, or pass `'\N'` to represent NULL.

For more advanced operations, including filtering, vector search, and index management, C++ applications can link directly against the `vrdb` library and include `db/database_manager.hpp`. Join operations are available through `query/join.hpp`.

The commands above assume a single-config CMake generator. For multi-config generators such as Visual Studio, executables are located under `build/core/Debug/` or `build/sql/Debug/`, with the `.exe` extension on Windows.

### Building with SQL Support

SQL support is optional and can be enabled through CMake:

```sh
cmake -S . -B build/sql -DCMAKE_BUILD_TYPE=Debug -DVRDB_ENABLE_SQL=ON
cmake --build build/sql --config Debug --parallel
ctest --test-dir build/sql -C Debug --output-on-failure
```

We can now execute a SQL query against the table created in the previous example:

```sh
./build/sql/vrdb_cli ./data/quickstart sql \
  "SELECT title, published FROM documents WHERE category = 'systems' AND published >= 2024 ORDER BY COSINE_DISTANCE(embedding, '[0.8,0.1,0.1]') LIMIT 5;"
```

Our SQL frontend currently supports a subset of SQL, including:

- `CREATE TABLE`, `INSERT INTO`, and `DROP TABLE`.
- `SELECT` with column projection, AND-combined predicates, NULL tests, `LIMIT`, and `OFFSET`.
- Vector distance comparisons and nearest-neighbor queries using `ORDER BY` with a distance function and a top-k limit.
- Inner joins using qualified column projections, with either equality or vector distance as the join condition.

The SQL frontend is intended to expose the functionality of our existing database engine rather than implement the entirety of SQL. Statements outside the supported subset are rejected.

## SQL Lab

We built an interactive web interface to demonstrate how a SQL statement is processed by our database, from parsing to execution.

The interface allows users to inspect:

- The tables and their stored data.
- The abstract syntax tree generated by the Hyrise parser.
- The translation of SQL expressions into our internal query representation.
- The corresponding database API calls and their arguments.
- Individual predicate evaluations and final query results.

The numbered predicates in the syntax tree correspond to individual row checks. These checks are reconstructed by executing each predicate separately against the database.

To launch SQL Lab, first build the database with SQL support enabled, then run:

```sh
python3 tools/sql_lab.py --trace ./build/sql/vrdb_sql_trace --database ./data/sql_lab
```

Navigate to [http://127.0.0.1:8080](http://127.0.0.1:8080) and select **Load sample data**.

The sample database uses manually defined vectors representing the sweetness and sourness of different foods, making it easier to understand the behavior of vector queries without requiring an external embedding model.

The server is implemented using Python's standard library and runs locally, handling one request at a time.

## Repository Structure

```text
include/       Public C++ interfaces and data types
src/           Core database implementation, CLI, and SQL frontend
cmake/         Hyrise SQL parser integration
third_party/   External dependencies, patches, and licenses
tests/         Unit tests, integration tests, and HNSW recall tests
benchmarks/    Parallel query and nearest-neighbor benchmarks
tools/         SQL tracing and local web server
web/sql/       SQL Lab frontend and sample data
scripts/       Synthetic database generation
```

## Limitations

The primary focus of this project is integrating relational query processing and vector similarity search into a single database engine. As a result, there are several limitations in the current implementation:

- **Storage:** CSV storage simplifies persistence and makes the underlying data easy to inspect, but updates and deletions require rewriting the table. Insertions also require reading existing rows before appending. We do not currently implement transactions, write-ahead logging, or power-loss recovery.
- **Concurrency:** Although we parallelize individual scan queries, the database does not provide concurrency control between independent callers. Database operations must be externally serialized.
- **Vector indexing:** HNSW graphs and their associated row caches must fit in memory. We do not currently support incremental index maintenance or cache eviction.
- **Query processing:** We do not implement relational indexes, a query optimizer, aggregation, outer joins, or general-purpose sorting.
- **SQL:** The SQL frontend supports a limited subset of the language. Operations such as `OR`, subqueries, `UPDATE`, and `DELETE` are not currently supported through SQL, although row updates and deletions are available through the CLI and C++ API.
