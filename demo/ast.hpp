#pragma once

#include "SQLParser.h"

#include <string>
#include <vector>

namespace demo {

// An owned copy of the Hyrise syntax tree, for display.
struct AstNode {
    std::string name;
    std::string detail;
    std::vector<AstNode> children{};
    bool extension{false}; // Produced by our VECTOR(n) grammar patch.
};

AstNode describeAst(const hsql::SQLStatement& statement);

} // namespace demo
