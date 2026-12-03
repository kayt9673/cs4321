#include "query/join.hpp"

#include "db/errors.hpp"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

using namespace vrdb;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error{message};
}

QueryResult oneColumn(const Column& column, std::initializer_list<Cell> cells) {
    QueryResult result{Schema{{column}}, {}, {}};
    for (const auto& cell : cells) {
        result.rows.emplace_back(std::vector<Cell>{cell});
        result.rowIds.push_back(result.rows.size());
    }
    return result;
}

void expectPairs(const std::vector<JoinMatch>& matches,
                 std::initializer_list<std::pair<std::size_t, std::size_t>> expected) {
    check(matches.size() == expected.size(), "unexpected join match count");
    std::size_t index{0};
    for (const auto& [left, right] : expected) {
        const auto& match{matches[index++]};
        check(match.leftIndex == left && match.rightIndex == right, "unexpected join pair");
    }
}

void expectError(const QueryResult& left, const QueryResult& right,
                 const JoinCondition& condition, std::string_view expected) {
    try {
        innerJoin(left, right, condition);
    } catch (const DatabaseError& error) {
        if (std::string_view{error.what()}.find(expected) != std::string_view::npos) return;
        throw std::runtime_error{"unexpected join error: " + std::string{error.what()}};
    }
    throw std::runtime_error{"expected join error: " + std::string{expected}};
}

void testIntegerJoin() {
    const QueryResult left{
        Schema{{Column{"label", DataType::TEXT}, Column{"group", DataType::INTEGER}}},
        {Row{{std::string{"A"}, std::int64_t{7}}},
         Row{{std::string{"B"}, std::int64_t{7}}},
         Row{{std::string{"C"}, std::int64_t{8}}},
         Row{{std::string{"D"}, nullCell()}}},
        {41, 52, 63, 74},
    };
    const auto right{oneColumn(Column{"key", DataType::INTEGER},
                              {std::int64_t{7}, std::int64_t{9}, std::int64_t{7}, nullCell()})};

    const auto matches{innerJoin(left, right, EqualJoin{"group", "key"})};
    expectPairs(matches, {{0, 0}, {0, 2}, {1, 0}, {1, 2}});
    check(left.rowIds[matches.back().leftIndex] == 52, "left RowId lookup is incorrect");
    check(right.rowIds[matches.back().rightIndex] == 3, "right RowId lookup is incorrect");
    for (const auto& match : matches) {
        check(!match.distance, "equality matches must not have a distance");
    }
}

void testTextJoin() {
    const Column topic{"topic", DataType::TEXT};
    const auto left{oneColumn(topic, {std::string{"Account"}, std::string{}, nullCell()})};
    const auto right{oneColumn(topic, {std::string{"account"}, std::string{}, nullCell(),
                                      std::string{"Account"}})};
    expectPairs(innerJoin(left, right, EqualJoin{"topic", "topic"}), {{0, 3}, {1, 1}});

    const auto other{oneColumn(topic, {std::string{"Shipping"}})};
    const auto empty{oneColumn(topic, {})};
    expectPairs(innerJoin(left, other, EqualJoin{"topic", "topic"}), {});
    expectPairs(innerJoin(empty, right, EqualJoin{"topic", "topic"}), {});
}

void testCosineJoin() {
    const Column embedding{"embedding", DataType::VECTOR, 2};
    const auto left{oneColumn(embedding, {std::vector<float>{1, 0}, nullCell()})};
    const auto right{oneColumn(embedding, {std::vector<float>{1, 0}, std::vector<float>{0, 1},
                                          std::vector<float>{-1, 0}, nullCell()})};

    const auto matches{innerJoin(left, right, CosineWithin{"embedding", "embedding", 1.0})};
    expectPairs(matches, {{0, 0}, {0, 1}});
    check(matches[0].distance == 0.0, "identical vectors should have distance zero");
    check(matches[1].distance == 1.0, "the threshold boundary should match");

    const auto zero{oneColumn(embedding, {std::vector<float>{0, 0}})};
    expectError(left, zero, CosineWithin{"embedding", "embedding", 1.0}, "zero vectors");
}

void testValidation() {
    const auto integer{oneColumn(Column{"key", DataType::INTEGER}, {std::int64_t{1}})};
    const auto text{oneColumn(Column{"key", DataType::TEXT}, {std::string{"1"}})};
    const auto vector2{oneColumn(Column{"key", DataType::VECTOR, 2}, {})};
    const auto vector3{oneColumn(Column{"key", DataType::VECTOR, 3}, {})};
    const auto invalid{oneColumn(Column{"key", DataType::INTEGER}, {std::string{"1"}})};

    expectError(integer, integer, EqualJoin{"Key", "key"}, "unknown left join column: Key");
    expectError(integer, integer, EqualJoin{"key", "missing"}, "unknown right join column: missing");
    expectError(integer, text, EqualJoin{"key", "key"}, "equality join");
    expectError(vector2, vector2, EqualJoin{"key", "key"}, "equality join");
    expectError(vector2, integer, CosineWithin{"key", "key", 0.25}, "two VECTOR columns");
    expectError(vector2, vector3, CosineWithin{"key", "key", 0.25}, "matching vector dimensions");
    expectError(invalid, integer, EqualJoin{"key", "key"}, "expects INTEGER");
    for (double threshold : {-1.0, std::numeric_limits<double>::infinity(),
                            std::numeric_limits<double>::quiet_NaN()}) {
        expectError(vector2, vector2, CosineWithin{"key", "key", threshold}, "threshold");
    }
}

} // namespace

int main() {
    try {
        testIntegerJoin();
        testTextJoin();
        testCosineJoin();
        testValidation();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
