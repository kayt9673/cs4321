#include "ast.hpp"

#include <charconv>
#include <sstream>

namespace vrdb {
namespace {

constexpr unsigned maxExpressionDepth{64};

std::string operatorName(hsql::OperatorType op) {
    switch (op) {
    case hsql::kOpAnd:
        return "AND";
    case hsql::kOpOr:
        return "OR";
    case hsql::kOpNot:
        return "NOT";
    case hsql::kOpIsNull:
        return "IS NULL";
    case hsql::kOpUnaryMinus:
        return "Unary minus";
    case hsql::kOpEquals:
        return "=";
    case hsql::kOpNotEquals:
        return "<>";
    case hsql::kOpLess:
        return "<";
    case hsql::kOpLessEq:
        return "<=";
    case hsql::kOpGreater:
        return ">";
    case hsql::kOpGreaterEq:
        return ">=";
    default:
        return "Operator " + std::to_string(op);
    }
}

SqlAstNode expressionNode(const hsql::Expr* expr, unsigned depth = 0) {
    if (!expr) return {"Absent", ""};
    if (depth > maxExpressionDepth) return {"Depth limit", "Expression is too deeply nested"};
    SqlAstNode node{"Expression", std::to_string(expr->type)};
    switch (expr->type) {
    case hsql::kExprLiteralInt:
        node = expr->isBoolLiteral ? SqlAstNode{"Boolean literal", expr->ival ? "true" : "false"}
                                   : SqlAstNode{"Integer literal", std::to_string(expr->ival)};
        break;
    case hsql::kExprLiteralFloat: {
        char value[32];
        const auto [end, error]{std::to_chars(value, value + sizeof value, expr->fval)};
        node = {"Float literal", std::string(value, end)};
        break;
    }
    case hsql::kExprLiteralString:
        node = {"String literal", expr->name};
        break;
    case hsql::kExprLiteralNull:
        node = {"NULL literal", ""};
        break;
    case hsql::kExprColumnRef:
        node = {"Column reference",
                expr->table ? std::string{expr->table} + "." + expr->name : expr->name};
        break;
    case hsql::kExprStar:
        node = {"Star", "*"};
        break;
    case hsql::kExprFunctionRef:
        node = {"Function call", expr->name};
        break;
    case hsql::kExprOperator:
        node = {"Operator", operatorName(expr->opType)};
        break;
    case hsql::kExprArray:
        node = {"Array expression", ""};
        break;
    case hsql::kExprParameter:
        node = {"Parameter", "?"};
        break;
    default:
        break;
    }
    if (expr->alias) node.children.push_back({"Alias", expr->alias});
    if (expr->expr) node.children.push_back(expressionNode(expr->expr, depth + 1));
    if (expr->expr2) node.children.push_back(expressionNode(expr->expr2, depth + 1));
    if (expr->exprList) {
        for (const auto* child : *expr->exprList)
            node.children.push_back(expressionNode(child, depth + 1));
    }
    return node;
}

SqlAstNode clause(std::string name, const hsql::Expr* expr) {
    return {std::move(name), "", {expressionNode(expr)}};
}

std::string tableName(const hsql::TableRef* table) {
    return table && table->name ? table->name : "Table expression";
}

SqlAstNode fromNode(const hsql::TableRef& table) {
    if (table.type != hsql::kTableJoin || !table.join) return {"FROM", tableName(&table)};

    const auto& join{*table.join};
    SqlAstNode node{"JOIN", join.type == hsql::kJoinInner ? "INNER" : "Other join type"};
    node.children.push_back({"Left table", tableName(join.left)});
    node.children.push_back({"Right table", tableName(join.right)});
    if (join.condition) node.children.push_back(clause("ON", join.condition));
    return {"FROM", "", {std::move(node)}};
}

SqlAstNode selectNode(const hsql::SelectStatement& select) {
    SqlAstNode root{"SELECT", ""};
    SqlAstNode columns{"Projection", ""};
    if (select.selectList) {
        for (const auto* expr : *select.selectList)
            columns.children.push_back(expressionNode(expr));
    }
    root.children.push_back(std::move(columns));
    if (select.fromTable) root.children.push_back(fromNode(*select.fromTable));
    if (select.whereClause) root.children.push_back(clause("WHERE", select.whereClause));
    if (select.order) {
        for (const auto* order : *select.order)
            root.children.push_back({"ORDER BY", order->type == hsql::kOrderAsc ? "ASC" : "DESC",
                                     {expressionNode(order->expr)}});
    }
    if (select.limit && select.limit->limit) root.children.push_back(clause("LIMIT", select.limit->limit));
    if (select.limit && select.limit->offset)
        root.children.push_back(clause("OFFSET", select.limit->offset));
    // Unsupported clauses still appear, so the tree shows what translation rejects.
    if (select.selectDistinct) root.children.push_back({"DISTINCT", ""});
    if (select.groupBy) root.children.push_back({"GROUP BY", "Present"});
    if (select.setOperations) root.children.push_back({"Set operations", "Present"});
    if (select.withDescriptions) root.children.push_back({"WITH", "Present"});
    return root;
}

SqlAstNode createNode(const hsql::CreateStatement& create) {
    SqlAstNode root{"CREATE", create.tableName ? create.tableName : ""};
    if (!create.columns) return root;
    for (const auto* column : *create.columns) {
        std::ostringstream type;
        type << column->type;
        const bool vector{column->type.data_type == hsql::DataType::VECTOR};
        root.children.push_back({"Column definition", column->name,
                                 {{"Type", type.str(), {}, vector},
                                  {"Nullable", column->nullable ? "true" : "false"}}});
    }
    return root;
}

SqlAstNode insertNode(const hsql::InsertStatement& insert) {
    SqlAstNode root{"INSERT", insert.tableName};
    if (insert.columns) {
        for (const auto* column : *insert.columns)
            root.children.push_back({"Target column", column});
    }
    if (insert.values) {
        for (const auto* value : *insert.values)
            root.children.push_back(expressionNode(value));
    }
    return root;
}

} // namespace

SqlAstNode describeAst(const hsql::SQLStatement& statement) {
    switch (statement.type()) {
    case hsql::kStmtSelect:
        return selectNode(static_cast<const hsql::SelectStatement&>(statement));
    case hsql::kStmtCreate:
        return createNode(static_cast<const hsql::CreateStatement&>(statement));
    case hsql::kStmtInsert:
        return insertNode(static_cast<const hsql::InsertStatement&>(statement));
    case hsql::kStmtDrop: {
        const auto& drop{static_cast<const hsql::DropStatement&>(statement)};
        return {"DROP", drop.name ? drop.name : ""};
    }
    default:
        return {"Statement", std::to_string(statement.type())};
    }
}

} // namespace vrdb
