#include "ast.hpp"

#include "db/database_manager.hpp"
#include "sql/frontend.hpp"

#include <charconv>
#include <chrono>
#include <cmath>
#include <iostream>
#include <iterator>
#include <string>
#include <type_traits>

// Emit one JSON document for sql_lab.py. The frontend keeps no trace of its own,
// so this tool rebuilds one from its own Hyrise parse and the public translate and
// run calls. INTEGER cells and RowIds travel as strings so JavaScript keeps all 64 bits.
namespace {

enum class Stage { PARSE, TRANSLATE, EXECUTE, COMPLETE };

struct Trace {
    Stage stage{Stage::PARSE};
    demo::AstNode ast;
    std::optional<vrdb::SqlPlan> plan;
    double totalMs{0};
};

std::ostream& out{std::cout};

std::string quoted(const std::string& value) {
    std::string result{"\""};
    constexpr char digits[] = "0123456789abcdef";
    for (unsigned char ch : value) {
        if (ch == '"' || ch == '\\') {
            result += '\\';
            result += static_cast<char>(ch);
        } else if (ch < 0x20) {
            result += "\\u00";
            result += digits[ch >> 4];
            result += digits[ch & 15];
        } else {
            result += static_cast<char>(ch);
        }
    }
    return result + '"';
}

void writeString(const std::string& value) { out << quoted(value); }

void writeBool(bool value) { out << (value ? "true" : "false"); }

// Shortest round-trip form, so a stored 0.95f prints as 0.95.
template <typename Float> void writeNumber(Float value) {
    if (!std::isfinite(value)) {
        writeString(std::isnan(value) ? "NaN" : (value < 0 ? "-Infinity" : "Infinity"));
        return;
    }
    char buffer[32];
    const auto [end, error]{std::to_chars(buffer, buffer + sizeof buffer, value)};
    out.write(buffer, end - buffer);
}

template <typename Range, typename Writer> void writeArray(const Range& range, Writer writer) {
    out << '[';
    bool first{true};
    for (const auto& value : range) {
        if (!first) out << ',';
        first = false;
        writer(value);
    }
    out << ']';
}

template <typename T, typename Writer> void writeOptional(const std::optional<T>& value, Writer writer) {
    if (value)
        writer(*value);
    else
        out << "null";
}

void writeCell(const vrdb::Cell& value) {
    std::visit(
        [](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::monostate>)
                out << "null";
            else if constexpr (std::is_same_v<T, std::string>)
                writeString(item);
            else if constexpr (std::is_same_v<T, std::int64_t>)
                writeString(std::to_string(item));
            else
                writeArray(item, writeNumber<float>);
        },
        value);
}

void writeColumns(const std::vector<vrdb::Column>& columns) {
    writeArray(columns, [](const vrdb::Column& column) {
        out << "{\"name\":" << quoted(column.name)
            << ",\"type\":" << quoted(std::string{vrdb::dataTypeName(column.type)})
            << ",\"dimension\":" << column.vectorDimension << ",\"nullable\":";
        writeBool(column.nullable);
        out << '}';
    });
}

const char* operatorSymbol(vrdb::ComparisonOperator op) {
    switch (op) {
    case vrdb::ComparisonOperator::EQUAL:
        return "=";
    case vrdb::ComparisonOperator::NOT_EQUAL:
        return "!=";
    case vrdb::ComparisonOperator::LESS_THAN:
        return "<";
    case vrdb::ComparisonOperator::LESS_THAN_OR_EQUAL:
        return "<=";
    case vrdb::ComparisonOperator::GREATER_THAN:
        return ">";
    case vrdb::ComparisonOperator::GREATER_THAN_OR_EQUAL:
        return ">=";
    }
    return "?";
}

const char* stageName(Stage stage) {
    switch (stage) {
    case Stage::PARSE:
        return "parse";
    case Stage::TRANSLATE:
        return "translate";
    case Stage::EXECUTE:
        return "execute";
    case Stage::COMPLETE:
        return "complete";
    }
    return "unknown";
}

void writeAst(const demo::AstNode& node) {
    out << "{\"name\":" << quoted(node.name) << ",\"detail\":" << quoted(node.detail)
        << ",\"extension\":";
    writeBool(node.extension);
    out << ",\"children\":";
    writeArray(node.children, writeAst);
    out << '}';
}

void writePredicate(const vrdb::Predicate& predicate) {
    std::visit(
        [](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            out << "{\"column\":" << quoted(item.column);
            if constexpr (std::is_same_v<T, vrdb::NullPredicate>) {
                out << ",\"kind\":\"NullPredicate\",\"operator\":"
                    << quoted(item.op == vrdb::NullOperator::IS_NULL ? "IS NULL" : "IS NOT NULL");
            } else if constexpr (std::is_same_v<T, vrdb::VectorPredicate>) {
                out << ",\"kind\":\"VectorPredicate\",\"operator\":" << quoted(operatorSymbol(item.op))
                    << ",\"metric\":"
                    << quoted(item.metric == vrdb::DistanceMetric::EUCLIDEAN ? "EUCLIDEAN" : "COSINE")
                    << ",\"threshold\":";
                writeNumber(item.threshold);
                out << ",\"reference\":";
                writeCell(item.referenceVector);
            } else {
                constexpr bool integer{std::is_same_v<T, vrdb::IntegerPredicate>};
                out << ",\"kind\":" << quoted(integer ? "IntegerPredicate" : "TextPredicate")
                    << ",\"operator\":" << quoted(operatorSymbol(item.op)) << ",\"value\":";
                writeCell(item.value);
            }
            out << '}';
        },
        predicate);
}

void writeJoinCondition(const vrdb::JoinCondition& condition) {
    std::visit(
        [](const auto& item) {
            constexpr bool cosine{std::is_same_v<std::decay_t<decltype(item)>, vrdb::CosineWithin>};
            out << "{\"kind\":" << quoted(cosine ? "CosineWithin" : "EqualJoin")
                << ",\"leftColumn\":" << quoted(item.leftColumn)
                << ",\"rightColumn\":" << quoted(item.rightColumn);
            if constexpr (cosine) {
                out << ",\"maxDistance\":";
                writeNumber(item.maxDistance);
            }
            out << '}';
        },
        condition);
}

void writePlan(const vrdb::SqlPlan& plan) {
    std::visit(
        [](const auto& step) {
            using Step = std::decay_t<decltype(step)>;
            if constexpr (std::is_same_v<Step, vrdb::Query>) {
                out << "{\"kind\":\"query\",\"table\":" << quoted(step.table) << ",\"projection\":";
                writeArray(step.projection, writeString);
                out << ",\"predicates\":";
                writeArray(step.predicates, writePredicate);
                out << ",\"limit\":";
                writeOptional(step.limit, [](std::size_t limit) { out << limit; });
                out << ",\"offset\":" << step.offset << '}';
            } else if constexpr (std::is_same_v<Step, vrdb::NearestNeighborQuery>) {
                out << "{\"kind\":\"nearest\",\"table\":" << quoted(step.table)
                    << ",\"column\":" << quoted(step.column) << ",\"metric\":"
                    << quoted(step.metric == vrdb::DistanceMetric::EUCLIDEAN ? "EUCLIDEAN" : "COSINE")
                    << ",\"reference\":";
                writeCell(step.referenceVector);
                out << ",\"k\":" << step.k << ",\"projection\":";
                writeArray(step.projection, writeString);
                out << ",\"predicates\":";
                writeArray(step.predicates, writePredicate);
                out << '}';
            } else if constexpr (std::is_same_v<Step, vrdb::SqlJoin>) {
                out << "{\"kind\":\"join\",\"leftTable\":" << quoted(step.leftTable)
                    << ",\"rightTable\":" << quoted(step.rightTable) << ",\"condition\":";
                writeJoinCondition(step.condition);
                out << ",\"projection\":";
                writeArray(step.projection, [](const vrdb::SqlColumnRef& ref) {
                    out << "{\"table\":" << quoted(ref.table) << ",\"column\":" << quoted(ref.column)
                        << '}';
                });
                out << '}';
            } else if constexpr (std::is_same_v<Step, vrdb::SqlCreateTable>) {
                out << "{\"kind\":\"createTable\",\"table\":" << quoted(step.table) << ",\"columns\":";
                writeColumns(step.schema.columns());
                out << '}';
            } else if constexpr (std::is_same_v<Step, vrdb::SqlInsert>) {
                out << "{\"kind\":\"insert\",\"table\":" << quoted(step.table) << ",\"row\":";
                writeArray(step.row.cells(), writeCell);
                out << '}';
            } else {
                out << "{\"kind\":\"dropTable\",\"table\":" << quoted(step.table) << '}';
            }
        },
        plan);
}

void writeTrace(const Trace& trace) {
    out << "{\"stage\":" << quoted(stageName(trace.stage)) << ",\"totalMs\":";
    writeNumber(trace.totalMs);
    out << ",\"ast\":";
    writeAst(trace.ast);
    out << ",\"plan\":";
    writeOptional(trace.plan, writePlan);
    out << '}';
}

// Record the elapsed time even when the statement fails.
struct Stopwatch {
    double& elapsedMs;
    std::chrono::steady_clock::time_point start{std::chrono::steady_clock::now()};
    ~Stopwatch() {
        elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
};

// The tool's own parse only feeds the tree view. A statement it cannot parse is left
// to translate(), which reports the frontend's own syntax error.
vrdb::SqlResult runTraced(vrdb::SqlFrontend& frontend, const std::string& sql, Trace& trace) {
    hsql::SQLParserResult parsed;
    if (sql.size() <= 65536 && sql.find('\0') == std::string::npos &&
        hsql::SQLParser::parse(sql, &parsed) && parsed.isValid() && parsed.size() == 1) {
        trace.ast = demo::describeAst(*parsed.getStatement(0));
        trace.stage = Stage::TRANSLATE;
    }
    Stopwatch stopwatch{trace.totalMs};
    trace.plan = frontend.translate(sql);
    trace.stage = Stage::EXECUTE;
    auto result{frontend.run(*trace.plan)};
    trace.stage = Stage::COMPLETE;
    return result;
}

void writeRowId(vrdb::RowId id) { writeString(std::to_string(id)); }

// Write the fields of a QueryResult inside an object the caller has opened.
void writeRowFields(const vrdb::QueryResult& rows) {
    out << "\"columns\":";
    writeColumns(rows.schema.columns());
    out << ",\"rowIds\":";
    writeArray(rows.rowIds, writeRowId);
    out << ",\"rows\":";
    writeArray(rows.rows, [](const vrdb::Row& row) { writeArray(row.cells(), writeCell); });
}

void writeResult(const vrdb::SqlResult& result) {
    if (const auto* rows = std::get_if<vrdb::QueryResult>(&result)) {
        out << "{\"kind\":\"rows\",";
        writeRowFields(*rows);
        out << '}';
    } else if (const auto* nearest = std::get_if<vrdb::NearestNeighborResult>(&result)) {
        out << "{\"kind\":\"nearest\",";
        writeRowFields(nearest->result);
        out << ",\"distances\":";
        writeArray(nearest->distances, writeNumber<double>);
        out << ",\"method\":"
            << quoted(nearest->method == vrdb::NearestNeighborMethod::HNSW ? "HNSW" : "EXACT") << '}';
    } else if (const auto* joined = std::get_if<vrdb::SqlJoinResult>(&result)) {
        out << "{\"kind\":\"join\",\"columns\":";
        writeColumns(joined->columns);
        out << ",\"hasDistance\":";
        writeBool(joined->hasDistance);
        out << ",\"rows\":";
        writeArray(joined->rows, [](const vrdb::SqlJoinedRow& row) {
            out << "{\"leftRowId\":";
            writeRowId(row.leftRowId);
            out << ",\"rightRowId\":";
            writeRowId(row.rightRowId);
            out << ",\"distance\":";
            writeOptional(row.distance, writeNumber<double>);
            out << ",\"values\":";
            writeArray(row.row.cells(), writeCell);
            out << '}';
        });
        out << '}';
    } else {
        const auto& command{std::get<vrdb::SqlCommandResult>(result)};
        out << "{\"kind\":\"command\",\"command\":" << quoted(command.command)
            << ",\"table\":" << quoted(command.table) << ",\"insertedRowId\":";
        writeOptional(command.insertedRowId, writeRowId);
        out << '}';
    }
}

constexpr std::size_t maxCatalogRows{50};

// Each predicate alone, run as its own select, so the page can show every check
// on every row. The statement's own result is unchanged.
std::vector<std::vector<vrdb::RowId>> passingRowIds(vrdb::DatabaseManager& database,
                                                     const std::string& table,
                                                     const std::vector<vrdb::Predicate>& predicates) {
    std::vector<std::vector<vrdb::RowId>> passing;
    for (const auto& predicate : predicates) {
        vrdb::Query single{};
        single.table = table;
        single.predicates = {predicate};
        passing.push_back(database.select(single).rowIds);
    }
    return passing;
}

std::vector<std::vector<vrdb::RowId>> passingRowIds(vrdb::DatabaseManager& database,
                                                     const vrdb::SqlPlan& plan) {
    if (const auto* query = std::get_if<vrdb::Query>(&plan))
        return passingRowIds(database, query->table, query->predicates);
    if (const auto* nearest = std::get_if<vrdb::NearestNeighborQuery>(&plan))
        return passingRowIds(database, nearest->table, nearest->predicates);
    return {};
}

void writeCatalog(vrdb::DatabaseManager& database) {
    // Read everything first, so a storage error cannot interrupt a half-written document.
    struct Table {
        std::string name;
        std::size_t rowCount;
        vrdb::QueryResult rows;
    };
    std::vector<Table> tables;
    for (const auto& name : database.listTables()) {
        vrdb::Query query{};
        query.table = name;
        query.limit = maxCatalogRows;
        tables.push_back({name, database.rowCount(name), database.select(query)});
    }
    out << "{\"ok\":true,\"tables\":";
    writeArray(tables, [](const Table& table) {
        out << "{\"name\":" << quoted(table.name) << ",\"rowCount\":" << table.rowCount << ',';
        writeRowFields(table.rows);
        out << '}';
    });
    out << "}\n";
}

} // namespace

int main(int argc, char** argv) {
    Trace trace;
    try {
        if (argc < 2 || argc > 3 || (argc == 3 && std::string{argv[2]} != "--catalog")) {
            throw std::invalid_argument{
                "Usage: vrdb_sql_trace <database-directory> [--catalog]; SQL is read from stdin"};
        }
        vrdb::DatabaseManager database{argv[1]};
        if (argc == 3) {
            writeCatalog(database);
            return 0;
        }
        const std::string sql{std::istreambuf_iterator<char>{std::cin}, std::istreambuf_iterator<char>{}};
        vrdb::SqlFrontend frontend{database};
        const auto result{runTraced(frontend, sql, trace)};
        // The per-check detail is optional: a statement that succeeded still reports success.
        std::vector<std::vector<vrdb::RowId>> passing;
        try {
            passing = passingRowIds(database, *trace.plan);
        } catch (const std::exception&) {
        }
        out << "{\"ok\":true,\"trace\":";
        writeTrace(trace);
        out << ",\"result\":";
        writeResult(result);
        out << ",\"passingRowIds\":";
        writeArray(passing, [](const std::vector<vrdb::RowId>& ids) { writeArray(ids, writeRowId); });
        out << "}\n";
    } catch (const std::exception& error) {
        out << "{\"ok\":false,\"error\":" << quoted(error.what()) << ",\"trace\":";
        writeTrace(trace);
        out << "}\n";
        return 1;
    }
}
