# Hyrise SQL Parser

Upstream: https://github.com/hyrise/sql-parser

Pinned commit: `ccd3f68b50bb2b96ce69afa7b956b3bd826643cc`

Archive SHA-256: `23431daabf893b35f0da756a49f4a6fadbb6367269cebfde67d8ea62aea9c0cd`

License: MIT, retained in `LICENSE` and in the downloaded source.

Enable with `-DVRDB_ENABLE_SQL=ON`. CMake downloads the pinned archive under
`build/_deps/`, copies it to `build/third_party/hyrise/`, and applies
`sql-parser.patch` there. Generated lexer/parser files stay in that build-local
copy. Nothing installs into system directories or changes the download cache.
The core library does not depend on Hyrise. SQL-disabled builds need no download,
Git, Bison, or Flex. SQL-enabled builds require Git, Bison >= 3.0, and Flex >= 2.6.
On Arch Linux, the corresponding packages are `git`, `bison`, and `flex`.

For offline builds, provide an already extracted, **unmodified** checkout using
`-DFETCHCONTENT_SOURCE_DIR_HYRISE=/path/to/sql-parser`. It must match the pinned
commit. CMake still makes and patches its own copy.

The patch adds a `VECTOR(n)` token, column-type grammar rule, AST enum value,
and type printer. Dimension uses Hyrise's existing type-length field. Our SQL
adapter converts that AST type directly to the existing VRDB `Column`.

The patch also fixes lexer edge cases needed for reliable execution:
integers use decimal rather than automatic octal interpretation, and invalid
characters, overflow, and unterminated strings produce invalid tokens rather
than EOF. Otherwise a valid SQL prefix could execute despite malformed trailing
input. These changes are covered by our SQL tests.

To update: choose a commit, recompute the archive hash, review/rebase the patch,
then run SQL-enabled and SQL-disabled builds and all tests. Do not manually edit
downloaded or generated files as the source of a change.
