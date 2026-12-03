#include "db/database_manager.hpp"
#include "db/errors.hpp"
#include "sql/frontend.hpp"

#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error{message};
}

template <typename Function> void fails(Function function, const std::string& expected) {
    try {
        function();
    } catch (const vrdb::DatabaseError& error) {
        check(std::string{error.what()}.find(expected) != std::string::npos,
              "Expected error containing '" + expected + "', received: " + error.what());
        return;
    }
    throw std::runtime_error{"Expected failure: " + expected};
}

void equal(const vrdb::QueryResult& left, const vrdb::QueryResult& right) {
    check(left.rowIds == right.rowIds, "RowIds differ from the C++ API");
    check(left.schema.size() == right.schema.size(), "Projection width differs");
    check(left.rows.size() == right.rows.size(), "Result row counts differ");
    for (std::size_t index{0}; index < left.schema.size(); ++index) {
        const auto& a{left.schema.column(index)};
        const auto& b{right.schema.column(index)};
        check(a.name == b.name && a.type == b.type && a.vectorDimension == b.vectorDimension &&
                  a.nullable == b.nullable,
              "Projected schemas differ");
    }
    for (std::size_t index{0}; index < left.rows.size(); ++index)
        check(left.rows[index].cells() == right.rows[index].cells(), "Row values differ");
}

bool hasVectorNode(const vrdb::SqlAstNode& node) {
    if (node.extension && node.detail == "VECTOR(3)") return true;
    for (const auto& child : node.children)
        if (hasVectorNode(child)) return true;
    return false;
}

} // namespace

int main(int argc, char** argv) {
    using namespace vrdb;
    try {
        check(argc == 2, "Provide a dedicated test database path");
        const std::filesystem::path path{argv[1]};
        check(path.filename() == "sql_test_database", "Unexpected test database directory");
        std::filesystem::remove_all(path);
        {
            DatabaseManager db{path};
            SqlFrontend sql{db};
            SqlTrace trace;
            sql.execute("CREATE TABLE documents (id INTEGER NOT NULL, rating INTEGER, title TEXT, "
                        "embedding VECTOR(3));",
                        &trace);
            check(hasVectorNode(trace.ast), "VECTOR must be represented directly in the parser AST");
            check(trace.stage == SqlStage::COMPLETE && trace.apiCalls.size() == 1,
                  "Missing CREATE execution trace");
            check(db.getSchema("documents").column("embedding").vectorDimension == 3,
                  "Vector dimension was lost");
            check(!db.getSchema("documents").column("id").nullable, "NOT NULL was lost");
            const auto first{
                sql.execute("INSERT INTO documents VALUES (10, 8, 'Vector DB', '[1,0,0]');")};
            check(std::get<SqlCommandResult>(first).insertedRowId == 1,
                  "Internal RowId must differ from logical id");
            sql.execute("INSERT INTO documents (title, embedding, id, rating) VALUES ('Draft', "
                        "'[1,0,0]', 20, 9)");
            sql.execute("INSERT INTO documents VALUES (30, 9, 'Far away', '[0,1,0]')");
            sql.execute("INSERT INTO documents VALUES (40, NULL, 'Missing', NULL)");
            sql.execute("INSERT INTO documents VALUES (50, 7, 'Vector search', '[0.99,0.01,0]')");

            Query query{};
            query.table = "documents";
            query.projection = {"title", "id"};
            query.predicates = {
                integerComparison("rating", ComparisonOperator::GREATER_THAN_OR_EQUAL, 7),
                textComparison("title", ComparisonOperator::NOT_EQUAL, "Draft"),
                vectorDistanceLessThan("embedding", {1, 0, 0}, 0.2)};
            query.offset = 1;
            query.limit = 10;
            const auto result{
                sql.execute("SELECT title, id FROM documents WHERE (rating >= 7 AND title <> 'Draft') "
                            "AND L2_DISTANCE(embedding, '[1,0,0]') < 0.2 LIMIT 10 OFFSET 1",
                            &trace)};
            equal(std::get<QueryResult>(result), db.select(query));
            check(std::get<QueryResult>(result).rowIds == std::vector<RowId>{5},
                  "Pagination must follow filtering");
            const auto* translated{trace.plan ? std::get_if<Query>(&*trace.plan) : nullptr};
            check(translated && translated->predicates.size() == 3,
                  "Translated query is absent from trace");
            check(trace.apiCalls == std::vector<std::string>{"DatabaseManager::select(Query)"},
                  "Trace must describe the actual public call");
            check(trace.parseMs >= 0 && trace.translateMs >= 0 && trace.executeMs >= 0,
                  "Invalid timings");

            auto select = [&](const std::string& statement) {
                return std::get<QueryResult>(sql.execute(statement));
            };
            check(select("SELECT * FROM documents WHERE embedding IS NULL").rowIds ==
                      std::vector<RowId>{4},
                  "IS NULL failed");
            check(select("SELECT * FROM documents WHERE embedding IS NOT NULL").rows.size() == 4,
                  "IS NOT NULL failed");
            check(select("SELECT * FROM documents WHERE rating != 9").rowIds ==
                      std::vector<RowId>({1, 5}),
                  "NULL must not match inequality");
            check(select("SELECT * FROM documents WHERE COSINE_DISTANCE(embedding, '[0,1,0]') = 0")
                          .rowIds == std::vector<RowId>{3},
                  "Cosine predicate failed");
            check(select("SELECT * FROM documents LIMIT 0").rows.empty(), "LIMIT 0 failed");

            NearestNeighborQuery nearest{"documents", "embedding", {1, 0, 0}, DistanceMetric::EUCLIDEAN, 2};
            nearest.projection = {"title"};
            const auto topK{std::get<NearestNeighborResult>(sql.execute(
                "SELECT title FROM documents ORDER BY L2_DISTANCE(embedding, '[1,0,0]') LIMIT 2", &trace))};
            const auto direct{db.nearestNeighbors(nearest)};
            check(topK.result.rowIds == direct.result.rowIds && topK.distances == direct.distances,
                  "SQL top-k must match nearestNeighbors");
            check(trace.apiCalls == std::vector<std::string>{"DatabaseManager::nearestNeighbors(NearestNeighborQuery)"},
                  "Top-k must call nearestNeighbors");
            nearest.metric = DistanceMetric::COSINE;
            nearest.k = 5;
            nearest.predicates = {integerComparison("rating", ComparisonOperator::GREATER_THAN_OR_EQUAL, 9)};
            const auto filtered{std::get<NearestNeighborResult>(sql.execute(
                "SELECT title FROM documents WHERE rating >= 9 "
                "ORDER BY COSINE_DISTANCE(embedding, '[1,0,0]') LIMIT 5"))};
            check(filtered.result.rowIds == db.nearestNeighbors(nearest).result.rowIds,
                  "Filtered SQL top-k must match nearestNeighbors");
            check(select("SELECT * FROM documents OFFSET 99").rows.empty(), "Offset-only query failed");

            sql.execute("CREATE TABLE literals (n BIGINT, text_value TEXT)");
            sql.execute(
                "INSERT INTO literals VALUES (-9223372036854775808, 'It''s VECTOR(3); -- text')");
            sql.execute("INSERT INTO literals VALUES (9223372036854775807, '')");
            sql.execute("INSERT INTO literals VALUES (010, '[1,2,3]')");
            const auto literals{select("SELECT * FROM literals")};
            check(std::get<std::int64_t>(literals.rows[0].cell(0)) ==
                      std::numeric_limits<std::int64_t>::min(),
                  "INT64 minimum failed");
            check(std::get<std::int64_t>(literals.rows[1].cell(0)) ==
                      std::numeric_limits<std::int64_t>::max(),
                  "INT64 maximum failed");
            check(std::get<std::int64_t>(literals.rows[2].cell(0)) == 10,
                  "SQL integers must use decimal");
            check(std::get<std::string>(literals.rows[0].cell(1)) == "It's VECTOR(3); -- text",
                  "SQL string escaping failed");
            check(std::holds_alternative<std::string>(literals.rows[2].cell(1)),
                  "TEXT must not be coerced to VECTOR");
            sql.execute(
                "CREATE TABLE dimensions (small VECTOR(1), medium VECTOR(384), large VECTOR(768))");
            check(db.getSchema("dimensions").column("large").vectorDimension == 768,
                  "Large dimension failed");

            for (const auto* invalid :
                 {"CREATE TABLE bad (v VECTOR(0))", "CREATE TABLE bad (x INT, x TEXT)",
                  "CREATE TABLE bad (v VARCHAR(10))", "CREATE TABLE bad (v INT PRIMARY KEY)",
                  "CREATE TABLE bad (v INT UNIQUE)", "CREATE TABLE bad (v INT NULL NOT NULL)",
                  "CREATE TABLE bad AS SELECT * FROM documents", "CREATE TABLE bad (v VECTOR(-1))",
                  "CREATE TABLE bad (v INT); DROP TABLE documents;", "CREATE TABLE bad (v INT) @",
                  "CREATE TABLE bad (v INT) 'unterminated"}) {
                fails([&] { sql.execute(invalid, &trace); }, "");
                check(!db.hasTable("bad"), "Rejected CREATE mutated the database");
            }
            for (const auto* invalid :
                 {"SELECT DISTINCT title FROM documents", "SELECT title FROM documents ORDER BY title",
                  "SELECT COUNT(*) FROM documents", "SELECT * FROM documents WHERE id = 10 OR id = 20",
                  "SELECT title AS renamed FROM documents", "SELECT * FROM documents d",
                  "SELECT * FROM documents WHERE id = NULL", "SELECT * FROM documents WHERE id = TRUE",
                  "SELECT * FROM documents WHERE id = 1.2", "SELECT * FROM documents LIMIT -1",
                  "SELECT * FROM documents WHERE id = 9223372036854775808",
                  "SELECT * FROM documents WHERE id = id", "SELECT * FROM documents @",
                  "SELECT * FROM documents 'unterminated", "SELECT * FROM documents, literals",
                  "SELECT * FROM documents WHERE id IN (10,20)", "DELETE FROM documents WHERE id = 10",
                  "SELECT * FROM documents ORDER BY L2_DISTANCE(embedding, '[1,0,0]')",
                  "SELECT * FROM documents ORDER BY L2_DISTANCE(embedding, '[1,0,0]') DESC LIMIT 2",
                  "SELECT * FROM documents ORDER BY L2_DISTANCE(embedding, '[1,0,0]') LIMIT 2 OFFSET 1",
                  "SELECT * FROM documents ORDER BY L2_DISTANCE(embedding, '[1,0,0]'), id LIMIT 2",
                  "UPDATE documents SET title = 'x' WHERE id = 10"})
                fails([&] { sql.execute(invalid, &trace); }, "");
            check(db.rowCount("documents") == 5, "Unsupported SQL changed rows");
            fails(
                [&] {
                    sql.execute("SELECT * FROM documents WHERE L2_DISTANCE(embedding, '[1,0]') < 0.2");
                },
                "dimension");
            fails(
                [&] {
                    sql.execute(
                        "SELECT * FROM documents WHERE COSINE_DISTANCE(embedding, '[0,0,0]') < 0.2");
                },
                "zero");
            fails([&] { sql.execute("SELECT * FROM documents WHERE title = 8"); }, "non-integer");
            fails([&] { sql.execute("SELECT missing FROM documents"); }, "unknown column");
            fails([&] { sql.execute("INSERT INTO documents VALUES (60, 1, 'bad', '[1,0]')"); },
                  "dimension");
            fails([&] { sql.execute("INSERT INTO documents VALUES (NULL, 1, 'bad', '[1,0,0]')"); },
                  "NOT NULL");
            fails([&] { sql.execute("INSERT INTO documents VALUES (60, 1, 'bad', '[1,0,]')"); },
                  "comma");
            fails(
                [&] {
                    sql.execute("INSERT INTO documents (id,id,title,embedding) VALUES (60, 1, 'bad', "
                                "'[1,0,0]')");
                },
                "Duplicate");
            check(db.rowCount("documents") == 5, "Invalid INSERT wrote a row");
            std::string nul{"SELECT * FROM documents"};
            nul.push_back('\0');
            nul += "DROP TABLE documents";
            fails([&] { sql.execute(nul); }, "NUL");
            sql.execute("DROP TABLE dimensions");
            check(!db.hasTable("dimensions"), "DROP TABLE failed");
        }
        {
            DatabaseManager reopened{path};
            check(std::get<QueryResult>(SqlFrontend{reopened}.execute("SELECT * FROM documents"))
                          .rows.size() == 5,
                  "SQL-created data did not survive reopen");
            check(reopened.getSchema("documents").column("embedding").vectorDimension == 3,
                  "Vector metadata did not survive reopen");
        }
        std::filesystem::remove_all(path);
        std::cout << "SQL frontend tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
