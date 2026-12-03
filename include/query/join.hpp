#pragma once

#include "query/query.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace vrdb {

struct EqualJoin {
    std::string leftColumn;
    std::string rightColumn;
};

struct CosineWithin {
    std::string leftColumn;
    std::string rightColumn;
    double maxDistance;
};

using JoinCondition = std::variant<EqualJoin, CosineWithin>;

struct JoinMatch {
    std::size_t leftIndex;
    std::size_t rightIndex;
    std::optional<double> distance;
};

// Return indexes into the original results, in left-row then right-row order.
// NULL keys never match. Only cosine matches include a distance.
std::vector<JoinMatch> innerJoin(const QueryResult& left, const QueryResult& right,
                                 const JoinCondition& condition);

} // namespace vrdb
