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

// An owned copy of the parser AST, so no Hyrise types escape this module.
struct SqlAstNode {
    std::string name;
    std::string detail;
    std::vector<SqlAstNode> children{};
    bool extension{false}; // Produced by our VECTOR(n) grammar patch.
};

enum class SqlStage { PARSE, TRANSLATE, EXECUTE, COMPLETE };

// What each stage produced. After a failure, `stage` names the stage that failed.
struct SqlTrace {
    SqlStage stage{SqlStage::PARSE};
    SqlAstNode ast;
    std::optional<SqlPlan> plan;
    std::vector<std::string> apiCalls;
    double parseMs{0};
    double translateMs{0};
    double executeMs{0};
};

class SqlFrontend {
public:
    explicit SqlFrontend(DatabaseManager& database);
    // Execute one supported statement. A supplied trace also survives failures.
    SqlResult execute(std::string_view sql, SqlTrace* trace = nullptr);

private:
    DatabaseManager& database_;
};

} // namespace vrdb
