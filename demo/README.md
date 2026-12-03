# Live SQL demo

This branch exists only for the live demo. Do not merge it into `main`: main keeps
just the SQL frontend, and everything here is built on its public API.

The page follows one SQL statement: the stored tables on the left, and on the
right the Hyrise syntax tree, what our adapter builds from each branch, the
`DatabaseManager` calls with their real arguments, and the result.

## Build and run

The demo is its own CMake project. It builds the database from the parent
directory with the SQL frontend enabled, then adds `vrdb_sql_trace`.

```sh
cmake -S demo -B build-demo
cmake --build build-demo -j 8
ctest --test-dir build-demo -R demo --output-on-failure
python3 demo/sql_lab.py --database ./data/sql_lab
```

The first configure downloads Hyrise. To reuse a download from an existing
SQL-enabled build, add
`-DFETCHCONTENT_SOURCE_DIR_HYRISE=$PWD/build/_deps/hyrise-src`.

Open http://127.0.0.1:8080 and click **Load sample data** in an empty database
directory. It creates `fruits` and `people` from `web/sample.sql`; taste vectors
are `[sweet, sour]`. **Reset sample data** rebuilds only those two tables.

## Pieces

| File | Purpose |
| --- | --- |
| `sql_trace.cpp` | Runs one statement through `SqlFrontend::translate` and `run`, and prints a JSON trace |
| `ast.cpp` | Copies the Hyrise syntax tree for display |
| `sql_lab.py` | Loopback-only HTTP server for the page; handles one request at a time |
| `web/` | The page: static HTML, CSS, and JavaScript with no dependencies |
| `test_demo.py` | Trace and HTTP tests, run by `ctest` above |

Per-row checks on the left are recomputed by rerunning each predicate as its own
`select`. Timings cover translation and execution, not HTTP or process startup.
