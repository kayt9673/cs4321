#include "translate.hpp"

#include "db/errors.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace vrdb {
namespace {

constexpr unsigned maxConditionDepth{64};

void reject(bool condition, const std::string& feature) {
    if (condition) throw QueryError{"Unsupported SQL feature: " + feature};
}

std::string uppercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return value;
}

// Hyrise accepts these decorations on any expression; VRDB supports none of them.
void requirePlain(const hsql::Expr& expr) {
    reject(expr.alias || expr.table || expr.schema || expr.windowDescription || expr.distinct,
           "aliases, qualified columns, or window expressions");
}

std::int64_t integerLiteral(const hsql::Expr& expr) {
    requirePlain(expr);
    if (expr.type == hsql::kExprLiteralInt && !expr.isBoolLiteral) return expr.ival;
    if (expr.type == hsql::kExprOperator && expr.opType == hsql::kOpUnaryMinus && expr.expr) {
        requirePlain(*expr.expr);
        if (expr.expr->type == hsql::kExprLiteralInt && !expr.expr->isBoolLiteral &&
            expr.expr->ival >= 0)
            return -expr.expr->ival;
    }
    throw QueryError{"Expected an INTEGER literal"};
}

double numericLiteral(const hsql::Expr& expr) {
    requirePlain(expr);
    if (expr.type == hsql::kExprLiteralFloat && std::isfinite(expr.fval)) return expr.fval;
    if (expr.type == hsql::kExprOperator && expr.opType == hsql::kOpUnaryMinus && expr.expr &&
        expr.expr->type == hsql::kExprLiteralFloat) {
        requirePlain(*expr.expr);
        if (std::isfinite(expr.expr->fval)) return -expr.expr->fval;
    }
    return static_cast<double>(integerLiteral(expr));
}

std::size_t sizeLiteral(const hsql::Expr& expr) {
    const auto value{integerLiteral(expr)};
    if (value < 0 || static_cast<std::uint64_t>(value) > std::numeric_limits<std::size_t>::max())
        throw QueryError{"LIMIT and OFFSET must be nonnegative and in range"};
    return static_cast<std::size_t>(value);
}

// This SQL input convention is independent of CSV serialization.
std::vector<float> vectorLiteral(const hsql::Expr& expr) {
    requirePlain(expr);
    if (expr.type != hsql::kExprLiteralString) throw QueryError{"Expected a bracketed vector string"};
    const std::string input{expr.name};
    if (input.size() < 2 || input.front() != '[' || input.back() != ']')
        throw QueryError{"Invalid vector literal: " + input};
    std::istringstream stream{input.substr(1, input.size() - 2)};
    std::vector<float> values;
    stream >> std::ws;
    while (stream.peek() != std::char_traits<char>::eof()) {
        float value;
        if (!(stream >> value) || !std::isfinite(value)) throw QueryError{"Invalid vector coordinate"};
        values.push_back(value);
        stream >> std::ws;
        if (stream.peek() == std::char_traits<char>::eof()) break;
        if (stream.get() != ',') throw QueryError{"Expected a comma in vector literal"};
        stream >> std::ws;
        if (stream.peek() == std::char_traits<char>::eof())
            throw QueryError{"Trailing comma in vector literal"};
    }
    return values;
}

Cell cellLiteral(const hsql::Expr& expr, const Column& column) {
    requirePlain(expr);
    if (expr.type == hsql::kExprLiteralNull) return nullCell();
    if (isInteger(column.type)) return integerLiteral(expr);
    if (isVector(column.type)) return vectorLiteral(expr);
    if (expr.type != hsql::kExprLiteralString)
        throw QueryError{"Expected a TEXT literal for column " + column.name};
    return std::string{expr.name};
}

std::string columnName(const hsql::Expr& expr) {
    requirePlain(expr);
    if (expr.type != hsql::kExprColumnRef) throw QueryError{"Expected a column name"};
    return expr.name;
}

ComparisonOperator comparisonOperator(hsql::OperatorType op) {
    switch (op) {
    case hsql::kOpEquals:
        return ComparisonOperator::EQUAL;
    case hsql::kOpNotEquals:
        return ComparisonOperator::NOT_EQUAL;
    case hsql::kOpLess:
        return ComparisonOperator::LESS_THAN;
    case hsql::kOpLessEq:
        return ComparisonOperator::LESS_THAN_OR_EQUAL;
    case hsql::kOpGreater:
        return ComparisonOperator::GREATER_THAN;
    case hsql::kOpGreaterEq:
        return ComparisonOperator::GREATER_THAN_OR_EQUAL;
    default:
        throw QueryError{"Unsupported SQL comparison operator"};
    }
}

struct DistanceCall {
    std::string column;
    DistanceMetric metric;
    std::vector<float> reference;
};

// Read L2_DISTANCE(column, '[...]') or COSINE_DISTANCE(column, '[...]').
DistanceCall distanceCall(const hsql::Expr& function) {
    requirePlain(function);
    const auto name{uppercase(function.name)};
    reject(name != "L2_DISTANCE" && name != "COSINE_DISTANCE", "function " + name);
    if (!function.exprList || function.exprList->size() != 2)
        throw QueryError{"Distance functions require a column and reference vector"};
    return {columnName(*function.exprList->at(0)),
            name == "L2_DISTANCE" ? DistanceMetric::EUCLIDEAN : DistanceMetric::COSINE,
            vectorLiteral(*function.exprList->at(1))};
}

// Flatten an AND tree into the ordered predicates the executor evaluates.
void addPredicates(const hsql::Expr& expr, std::vector<Predicate>& predicates, unsigned depth = 0) {
    if (depth > maxConditionDepth) throw QueryError{"SQL condition nesting exceeds 64 levels"};
    requirePlain(expr);
    reject(expr.type != hsql::kExprOperator, "WHERE requires a comparison or NULL test");
    if (expr.opType == hsql::kOpAnd) {
        addPredicates(*expr.expr, predicates, depth + 1);
        addPredicates(*expr.expr2, predicates, depth + 1);
        return;
    }
    if (expr.opType == hsql::kOpIsNull) {
        predicates.push_back(isNull(columnName(*expr.expr)));
        return;
    }
    if (expr.opType == hsql::kOpNot && expr.expr && expr.expr->opType == hsql::kOpIsNull) {
        requirePlain(*expr.expr);
        predicates.push_back(isNotNull(columnName(*expr.expr->expr)));
        return;
    }
    reject(expr.opType == hsql::kOpOr || expr.opType == hsql::kOpNot, "OR and general NOT");

    const auto op{comparisonOperator(expr.opType)};
    if (!expr.expr || !expr.expr2) throw QueryError{"Incomplete SQL comparison"};
    const auto& left{*expr.expr};
    const auto& right{*expr.expr2};
    requirePlain(left);
    requirePlain(right);
    if (left.type == hsql::kExprFunctionRef) {
        auto call{distanceCall(left)};
        predicates.push_back(vectorDistance(std::move(call.column), call.metric,
                                            std::move(call.reference), op, numericLiteral(right)));
        return;
    }
    const auto column{columnName(left)};
    reject(right.type == hsql::kExprLiteralNull, "comparison with NULL; use IS NULL or IS NOT NULL");
    if (right.type == hsql::kExprLiteralString)
        predicates.push_back(textComparison(column, op, right.name));
    else
        predicates.push_back(integerComparison(column, op, integerLiteral(right)));
}

Query translateQuery(const hsql::SelectStatement& select) {
    reject(!select.fromTable || select.fromTable->type != hsql::kTableName,
           "SELECT requires one named table");
    reject(select.fromTable->alias || select.fromTable->schema, "table aliases and qualified tables");
    Query query{};
    query.table = select.fromTable->name;
    for (const auto* expr : *select.selectList) {
        requirePlain(*expr);
        if (expr->type == hsql::kExprFunctionRef) reject(true, "function " + uppercase(expr->name));
        if (expr->type == hsql::kExprStar)
            reject(select.selectList->size() != 1, "mixing * with named columns");
        else
            query.projection.push_back(columnName(*expr));
    }
    if (select.whereClause) addPredicates(*select.whereClause, query.predicates);
    if (select.limit) {
        if (select.limit->limit) query.limit = sizeLiteral(*select.limit->limit);
        if (select.limit->offset) query.offset = sizeLiteral(*select.limit->offset);
    }
    return query;
}

SqlColumnRef joinColumn(const hsql::Expr& expr, const hsql::JoinDefinition& join) {
    reject(expr.type != hsql::kExprColumnRef || !expr.table || expr.alias || expr.schema,
           "JOIN columns must use table.column");
    const std::string table{expr.table};
    if (table != join.left->name && table != join.right->name)
        throw QueryError{"Unknown table in JOIN: " + table};
    return {table, expr.name};
}

// Accept `l.a = r.b` or `COSINE_DISTANCE(l.a, r.b) <= threshold`, in either table order.
JoinCondition joinCondition(const hsql::JoinDefinition& join) {
    const auto& on{*join.condition};
    requirePlain(on);
    reject(on.type != hsql::kExprOperator || !on.expr || !on.expr2, "JOIN ON requires a comparison");
    const auto* left{on.expr};
    const auto* right{on.expr2};
    std::optional<double> threshold;
    if (on.opType == hsql::kOpLessEq && left->type == hsql::kExprFunctionRef &&
        uppercase(left->name) == "COSINE_DISTANCE") {
        requirePlain(*left);
        if (!left->exprList || left->exprList->size() != 2)
            throw QueryError{"COSINE_DISTANCE requires two JOIN columns"};
        threshold = numericLiteral(*right);
        right = left->exprList->at(1);
        left = left->exprList->at(0);
    } else {
        reject(on.opType != hsql::kOpEquals,
               "JOIN ON supports column equality or COSINE_DISTANCE(...) <= threshold");
    }

    auto first{joinColumn(*left, join)};
    auto second{joinColumn(*right, join)};
    if (first.table == second.table)
        throw QueryError{"JOIN ON must compare columns from different tables"};
    if (first.table == join.right->name) std::swap(first, second);
    if (threshold) return CosineWithin{first.column, second.column, *threshold};
    return EqualJoin{first.column, second.column};
}

SqlJoin translateJoin(const hsql::SelectStatement& select) {
    const auto& from{*select.fromTable};
    reject(!from.join || from.join->type != hsql::kJoinInner || !from.join->condition ||
               from.join->namedColumns,
           "only INNER JOIN with ON is supported");
    const auto& join{*from.join};
    reject(!join.left || !join.right || join.left->type != hsql::kTableName ||
               join.right->type != hsql::kTableName,
           "JOIN requires two named tables");
    reject(from.alias || join.left->alias || join.right->alias || join.left->schema ||
               join.right->schema,
           "table aliases and qualified tables");
    const std::string leftTable{join.left->name};
    reject(leftTable == join.right->name, "self JOIN");
    reject(select.whereClause || select.order || select.limit,
           "WHERE, ORDER BY, LIMIT, and OFFSET with JOIN");

    std::vector<SqlColumnRef> projection;
    for (const auto* expr : *select.selectList)
        projection.push_back(joinColumn(*expr, join));
    return {leftTable, join.right->name, joinCondition(join), std::move(projection)};
}

// ORDER BY a distance with LIMIT k is a top-k nearest-neighbor search over the same
// projection and predicates.
NearestNeighborQuery translateNearest(const hsql::SelectStatement& select, Query query) {
    reject(select.order->size() != 1, "ORDER BY with more than one key");
    const auto& order{*select.order->front()};
    reject(order.expr->type != hsql::kExprFunctionRef,
           "ORDER BY supports only L2_DISTANCE or COSINE_DISTANCE");
    reject(order.type != hsql::kOrderAsc || order.null_ordering != hsql::Undefined,
           "ORDER BY DESC and NULLS FIRST or LAST");
    if (!query.limit) throw QueryError{"ORDER BY a distance requires LIMIT k"};
    reject(query.offset != 0, "OFFSET with ORDER BY");
    auto call{distanceCall(*order.expr)};
    return {.table = std::move(query.table),
            .column = std::move(call.column),
            .referenceVector = std::move(call.reference),
            .metric = call.metric,
            .k = *query.limit,
            .projection = std::move(query.projection),
            .predicates = std::move(query.predicates)};
}

SqlPlan translateSelect(const hsql::SelectStatement& select) {
    reject(select.selectDistinct, "DISTINCT");
    reject(select.groupBy, "GROUP BY / HAVING");
    reject(select.setOperations, "UNION / INTERSECT / EXCEPT");
    reject(select.withDescriptions, "WITH");
    reject(select.lockings, "row locking");
    if (select.fromTable && select.fromTable->type == hsql::kTableJoin) return translateJoin(select);
    auto query{translateQuery(select)};
    if (!select.order) return query;
    return translateNearest(select, std::move(query));
}

Column translateColumn(const hsql::ColumnDefinition& definition) {
    if (const auto* constraints{definition.column_constraints}) {
        if (constraints->count(hsql::ConstraintType::Null) &&
            constraints->count(hsql::ConstraintType::NotNull))
            throw SchemaError{"Conflicting NULL and NOT NULL constraints"};
        for (const auto constraint : *constraints)
            reject(constraint != hsql::ConstraintType::Null &&
                       constraint != hsql::ConstraintType::NotNull,
                   "PRIMARY KEY, UNIQUE, and FOREIGN KEY");
    }
    reject(definition.references && !definition.references->empty(), "REFERENCES");

    switch (definition.type.data_type) {
    case hsql::DataType::INT:
    case hsql::DataType::BIGINT:
        return Column{definition.name, DataType::INTEGER, 0, definition.nullable};
    case hsql::DataType::TEXT:
        return Column{definition.name, DataType::TEXT, 0, definition.nullable};
    case hsql::DataType::VECTOR: {
        const auto dimension{definition.type.length};
        if (dimension <= 0 ||
            static_cast<std::uint64_t>(dimension) > std::numeric_limits<std::size_t>::max())
            throw SchemaError{"Vector dimension must be positive and in range"};
        return Column{definition.name, DataType::VECTOR, static_cast<std::size_t>(dimension),
                      definition.nullable};
    }
    default:
        throw QueryError{"Unsupported SQL column type"};
    }
}

SqlCreateTable translateCreate(const hsql::CreateStatement& create) {
    reject(create.type != hsql::kCreateTable || create.select || create.filePath || create.schema,
           "only plain CREATE TABLE is supported");
    reject(create.ifNotExists, "IF NOT EXISTS");
    reject(create.tableConstraints && !create.tableConstraints->empty(), "table constraints");
    if (!create.columns) throw QueryError{"CREATE TABLE requires column definitions"};
    std::vector<Column> columns;
    for (const auto* definition : *create.columns)
        columns.push_back(translateColumn(*definition));
    return {create.tableName, Schema{std::move(columns)}};
}

SqlInsert translateInsert(const hsql::InsertStatement& insert, const SchemaLookup& schemaOf) {
    reject(insert.type != hsql::kInsertValues || insert.schema,
           "only single-row INSERT VALUES is supported");
    const auto& schema{schemaOf(insert.tableName)};
    if (!insert.values || insert.values->size() != schema.size() ||
        (insert.columns && insert.columns->size() != schema.size()))
        throw QueryError{"INSERT must provide every column exactly once"};

    std::vector<Cell> cells(schema.size());
    std::unordered_set<std::size_t> seen;
    for (std::size_t index{0}; index < schema.size(); ++index) {
        const auto id{insert.columns ? schema.columnId(insert.columns->at(index))
                                     : std::optional<std::size_t>{index}};
        if (!id) throw QueryError{"Unknown INSERT column"};
        if (!seen.insert(*id).second) throw QueryError{"Duplicate INSERT column"};
        cells[*id] = cellLiteral(*insert.values->at(index), schema.column(*id));
    }
    Row row{std::move(cells)};
    schema.validateRow(row);
    return {insert.tableName, std::move(row)};
}

SqlDropTable translateDrop(const hsql::DropStatement& drop) {
    reject(drop.type != hsql::kDropTable || drop.schema || drop.ifExists,
           "only plain DROP TABLE is supported");
    return {drop.name};
}

} // namespace

SqlPlan translateStatement(const hsql::SQLStatement& statement, const SchemaLookup& schemaOf) {
    reject(statement.hints && !statement.hints->empty(), "query hints");
    switch (statement.type()) {
    case hsql::kStmtSelect:
        return translateSelect(static_cast<const hsql::SelectStatement&>(statement));
    case hsql::kStmtCreate:
        return translateCreate(static_cast<const hsql::CreateStatement&>(statement));
    case hsql::kStmtInsert:
        return translateInsert(static_cast<const hsql::InsertStatement&>(statement), schemaOf);
    case hsql::kStmtDrop:
        return translateDrop(static_cast<const hsql::DropStatement&>(statement));
    default:
        throw QueryError{"Unsupported SQL statement; use SELECT, CREATE TABLE, INSERT, or DROP TABLE"};
    }
}

} // namespace vrdb
