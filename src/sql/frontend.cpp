#include "sql/frontend.hpp"

#include "ast.hpp"
#include "translate.hpp"
#include "db/database_manager.hpp"
#include "db/errors.hpp"

#include <chrono>
#include <type_traits>
#include <utility>

namespace vrdb {
namespace {

constexpr std::size_t maxSqlBytes{65536};

using Clock = std::chrono::steady_clock;

// Record the scope's elapsed time, including when it exits by exception.
struct Timer {
    double& elapsedMs;
    Clock::time_point start{Clock::now()};
    ~Timer() { elapsedMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }
};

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

SqlJoinResult executeJoin(DatabaseManager& database, const SqlJoin& join,
                          std::vector<std::string>& calls) {
    const auto scan = [&](const std::string& table) {
        calls.push_back("DatabaseManager::select(" + table + ")");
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

    calls.push_back("innerJoin(left, right, condition)");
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

SqlResult executePlan(DatabaseManager& database, const SqlPlan& plan,
                      std::vector<std::string>& calls) {
    return std::visit(
        [&](const auto& step) -> SqlResult {
            using Step = std::decay_t<decltype(step)>;
            if constexpr (std::is_same_v<Step, Query>) {
                calls.push_back("DatabaseManager::select(Query)");
                return database.select(step);
            } else if constexpr (std::is_same_v<Step, NearestNeighborQuery>) {
                calls.push_back("DatabaseManager::nearestNeighbors(NearestNeighborQuery)");
                return database.nearestNeighbors(step);
            } else if constexpr (std::is_same_v<Step, SqlJoin>) {
                return executeJoin(database, step, calls);
            } else if constexpr (std::is_same_v<Step, SqlCreateTable>) {
                calls.push_back("DatabaseManager::createTable(" + step.table + ", Schema)");
                database.createTable(step.table, step.schema);
                return SqlCommandResult{"CREATE TABLE", step.table, std::nullopt};
            } else if constexpr (std::is_same_v<Step, SqlInsert>) {
                calls.push_back("DatabaseManager::insert(" + step.table + ", Row)");
                return SqlCommandResult{"INSERT", step.table, database.insert(step.table, step.row)};
            } else {
                calls.push_back("DatabaseManager::dropTable(" + step.table + ")");
                database.dropTable(step.table);
                return SqlCommandResult{"DROP TABLE", step.table, std::nullopt};
            }
        },
        plan);
}

} // namespace

SqlFrontend::SqlFrontend(DatabaseManager& database) : database_{database} {}

SqlResult SqlFrontend::execute(std::string_view sql, SqlTrace* suppliedTrace) {
    SqlTrace local;
    auto& trace{suppliedTrace ? *suppliedTrace : local};
    trace = SqlTrace{};

    hsql::SQLParserResult parsed;
    {
        Timer timer{trace.parseMs};
        parse(sql, parsed);
        trace.ast = describeAst(*parsed.getStatement(0));
    }

    trace.stage = SqlStage::TRANSLATE;
    {
        Timer timer{trace.translateMs};
        const auto schemaOf = [&](const std::string& table) -> const Schema& {
            trace.apiCalls.push_back("DatabaseManager::getSchema(" + table + ")");
            return database_.getSchema(table);
        };
        trace.plan = translate(*parsed.getStatement(0), schemaOf);
    }

    trace.stage = SqlStage::EXECUTE;
    auto result{[&] {
        Timer timer{trace.executeMs};
        return executePlan(database_, *trace.plan, trace.apiCalls);
    }()};
    trace.stage = SqlStage::COMPLETE;
    return result;
}

} // namespace vrdb
