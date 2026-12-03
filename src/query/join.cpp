#include "query/join.hpp"

#include "db/errors.hpp"
#include "vector/distance.hpp"

#include <cmath>
#include <string_view>
#include <utility>

namespace vrdb {
namespace {

std::size_t requireColumn(const Schema& schema, const std::string& name, std::string_view side) {
    const auto index{schema.columnId(name)};
    if (!index) {
        throw QueryError{"unknown " + std::string{side} + " join column: " + name};
    }
    return *index;
}

void validateKeys(const QueryResult& result, std::size_t column) {
    for (const auto& row : result.rows) {
        result.schema.validateCell(column, row.cell(column));
    }
}

} // namespace

std::vector<JoinMatch> innerJoin(const QueryResult& left, const QueryResult& right,
                                 const JoinCondition& condition) {
    const auto [leftColumn, rightColumn] = std::visit([&](const auto& match) {
        return std::pair{requireColumn(left.schema, match.leftColumn, "left"),
                         requireColumn(right.schema, match.rightColumn, "right")};
    }, condition);
    const auto& leftKeyColumn{left.schema.column(leftColumn)};
    const auto& rightKeyColumn{right.schema.column(rightColumn)};
    const auto* cosine{std::get_if<CosineWithin>(&condition)};

    if (cosine) {
        if (!isVector(leftKeyColumn.type) || !isVector(rightKeyColumn.type)) {
            throw QueryError{"cosine join requires two VECTOR columns"};
        }
        if (leftKeyColumn.vectorDimension != rightKeyColumn.vectorDimension) {
            throw QueryError{"cosine join requires matching vector dimensions: left " +
                             std::to_string(leftKeyColumn.vectorDimension) + ", right " +
                             std::to_string(rightKeyColumn.vectorDimension)};
        }
        if (!std::isfinite(cosine->maxDistance) || cosine->maxDistance < 0) {
            throw QueryError{"cosine join distance threshold must be finite and nonnegative"};
        }
    } else if (leftKeyColumn.type != rightKeyColumn.type ||
               (!isInteger(leftKeyColumn.type) && !isText(leftKeyColumn.type))) {
        throw QueryError{"equality join requires two INTEGER columns or two TEXT columns"};
    }

    validateKeys(left, leftColumn);
    validateKeys(right, rightColumn);

    std::vector<JoinMatch> matches;
    for (std::size_t leftIndex{0}; leftIndex < left.rows.size(); ++leftIndex) {
        const auto& leftKey{left.rows[leftIndex].cell(leftColumn)};
        if (isNullCell(leftKey)) continue;

        for (std::size_t rightIndex{0}; rightIndex < right.rows.size(); ++rightIndex) {
            const auto& rightKey{right.rows[rightIndex].cell(rightColumn)};
            if (isNullCell(rightKey)) continue;

            if (cosine) {
                const auto distance{cosineDistance(std::get<std::vector<float>>(leftKey),
                                                   std::get<std::vector<float>>(rightKey))};
                if (distance <= cosine->maxDistance) {
                    matches.push_back({leftIndex, rightIndex, distance});
                }
            } else if (leftKey == rightKey) {
                matches.push_back({leftIndex, rightIndex, std::nullopt});
            }
        }
    }
    return matches;
}

} // namespace vrdb
