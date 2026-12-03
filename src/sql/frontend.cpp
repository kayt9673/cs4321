#include "sql/frontend.hpp"

#include "translate.hpp"
#include "db/database_manager.hpp"
#include "db/errors.hpp"

#include <type_traits>
#include <utility>

namespace vrdb {
namespace {

constexpr std::size_t maxSqlBytes{65536};

void parse(std::string_view sql, hsql::SQLParserResult& parsed) {
    if (sql.size() > maxSqlBytes || sql.find('\0') != std::string_view::npos)
        throw QueryError{"SQL input must be at most 64 KiB and contain no NUL bytes"};
    if (!hsql::SQLParser::parse(std::string{sql}, &parsed) || !parsed.isValid()) {
        throw QueryError{"SQL syntax error at line " + std::to_string(parsed.errorLine() + 1) +
                         ", column " + std::to_string(parsed.errorColumn() + 1) + ": " +
                         (parsed.errorMsg() ? parsed.errorMsg() : "parser failed")};
    }
    if (parsed.size() != 1) throw QueryError{"Exactly one SQL statement is required"};
}

SqlJoinResult runJoin(DatabaseManager& database, const SqlJoin& join) {
    const auto scan = [&](const std::string& table) {
        Query query{};
        query.table = table;
        return database.select(query);
    };
    const auto left{scan(join.leftTable)};
    const auto right{scan(join.rightTable)};

    struct Source {
        bool fromLeft;
        std::size_t column;
    };
    std::vector<Source> sources;
    SqlJoinResult result{{}, {}, std::holds_alternative<CosineWithin>(join.condition)};
    for (const auto& ref : join.projection) {
        const bool fromLeft{ref.table == join.leftTable};
        const auto& schema{fromLeft ? left.schema : right.schema};
        const auto name{ref.table + "." + ref.column};
        const auto index{schema.columnId(ref.column)};
        if (!index) throw QueryError{"Unknown JOIN projection column: " + name};
        auto column{schema.column(*index)};
        column.name = name;
        result.columns.push_back(std::move(column));
        sources.push_back({fromLeft, *index});
    }

    const auto matches{innerJoin(left, right, join.condition)};
    result.rows.reserve(matches.size());
    for (const auto& match : matches) {
        const auto& leftRow{left.rows[match.leftIndex]};
        const auto& rightRow{right.rows[match.rightIndex]};
        std::vector<Cell> cells;
        cells.reserve(sources.size());
        for (const auto& [fromLeft, column] : sources)
            cells.push_back((fromLeft ? leftRow : rightRow).cell(column));
        result.rows.push_back({Row{std::move(cells)}, left.rowIds[match.leftIndex],
                               right.rowIds[match.rightIndex], match.distance});
    }
    return result;
}

} // namespace

SqlFrontend::SqlFrontend(DatabaseManager& database) : database_{database} {}

SqlResult SqlFrontend::execute(std::string_view sql) {
    return run(translate(sql));
}

SqlPlan SqlFrontend::translate(std::string_view sql) {
    hsql::SQLParserResult parsed;
    parse(sql, parsed);
    return translateStatement(*parsed.getStatement(0), [this](const std::string& table) -> const Schema& {
        return database_.getSchema(table);
    });
}

SqlResult SqlFrontend::run(const SqlPlan& plan) {
    return std::visit(
        [&](const auto& step) -> SqlResult {
            using Step = std::decay_t<decltype(step)>;
            if constexpr (std::is_same_v<Step, Query>) {
                return database_.select(step);
            } else if constexpr (std::is_same_v<Step, NearestNeighborQuery>) {
                return database_.nearestNeighbors(step);
            } else if constexpr (std::is_same_v<Step, SqlJoin>) {
                return runJoin(database_, step);
            } else if constexpr (std::is_same_v<Step, SqlCreateTable>) {
                database_.createTable(step.table, step.schema);
                return SqlCommandResult{"CREATE TABLE", step.table, std::nullopt};
            } else if constexpr (std::is_same_v<Step, SqlInsert>) {
                return SqlCommandResult{"INSERT", step.table, database_.insert(step.table, step.row)};
            } else {
                database_.dropTable(step.table);
                return SqlCommandResult{"DROP TABLE", step.table, std::nullopt};
            }
        },
        plan);
}

} // namespace vrdb
