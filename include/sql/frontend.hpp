#pragma once

#include "query/join.hpp"
#include "query/nearest_neighbor.hpp"
#include "query/query.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace vrdb {

class DatabaseManager;

// A translated statement: the public database API inputs built from one SQL statement.
struct SqlColumnRef {
    std::string table;
    std::string column;
};

struct SqlJoin {
    std::string leftTable;
    std::string rightTable;
    JoinCondition condition;
    std::vector<SqlColumnRef> projection;
};

struct SqlCreateTable {
    std::string table;
    Schema schema;
};

struct SqlInsert {
    std::string table;
    Row row;
};

struct SqlDropTable {
    std::string table;
};

using SqlPlan = std::variant<Query, NearestNeighborQuery, SqlJoin, SqlCreateTable, SqlInsert, SqlDropTable>;

struct SqlCommandResult {
    std::string command;
    std::string table;
    std::optional<RowId> insertedRowId;
};

struct SqlJoinedRow {
    Row row;
    RowId leftRowId;
    RowId rightRowId;
    std::optional<double> distance;
};

struct SqlJoinResult {
    std::vector<Column> columns;
    std::vector<SqlJoinedRow> rows;
    bool hasDistance;
};

using SqlResult = std::variant<QueryResult, NearestNeighborResult, SqlJoinResult, SqlCommandResult>;

class SqlFrontend {
public:
    explicit SqlFrontend(DatabaseManager& database);
    // Parse and translate one statement, then run it.
    SqlResult execute(std::string_view sql);
    // Parse one statement and translate it into database API inputs without running it.
    // Only INSERT reads the catalog, to type its literals.
    SqlPlan translate(std::string_view sql);
    // Make the public DatabaseManager calls a translated statement describes.
    SqlResult run(const SqlPlan& plan);

private:
    DatabaseManager& database_;
};

} // namespace vrdb
