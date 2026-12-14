#pragma once

#include "duckdb/parser/parsed_expression.hpp"
#include "duckdb/planner/bind_context.hpp"

namespace duckdb {
namespace oracle_compat {

unique_ptr<ParsedExpression> ExtractRowNum(unique_ptr<ParsedExpression> &where, BindContext &context,
                                           const identifier_map_t<idx_t> &aliases);

} // namespace oracle_compat
} // namespace duckdb
