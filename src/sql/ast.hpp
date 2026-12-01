#pragma once

#include "sql/frontend.hpp"

#include "SQLParser.h"

namespace vrdb {

SqlAstNode describeAst(const hsql::SQLStatement& statement);

} // namespace vrdb
