#pragma once

#include "sql/frontend.hpp"

#include "SQLParser.h"

#include <functional>
#include <string>

namespace vrdb {

using SchemaLookup = std::function<const Schema&(const std::string& table)>;

// Validate the supported SQL subset and build database API inputs. Rejects
// everything else before any mutation. Only INSERT looks up a schema, to type
// its literals.
SqlPlan translateStatement(const hsql::SQLStatement& statement, const SchemaLookup& schemaOf);

} // namespace vrdb
