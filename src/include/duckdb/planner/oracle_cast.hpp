#pragma once

#include "duckdb/planner/expression.hpp"

namespace duckdb {
namespace oracle_compat {

void NumericLiteral(unique_ptr<Expression> &expr);
void NumericComparison(unique_ptr<Expression> &left, unique_ptr<Expression> &right);
void SimplifyCumeDistFilter(unique_ptr<Expression> &filter);
void Arithmetic(const Identifier &name, vector<unique_ptr<Expression>> &args);
void TextArguments(ClientContext &context, const Identifier &name, vector<unique_ptr<Expression>> &args);
const char *RegexpFunction(ClientContext &context, const Identifier &name, vector<unique_ptr<Expression>> &args);
const char *TemporalFunction(ClientContext &context, const Identifier &name, bool is_operator,
                             vector<unique_ptr<Expression>> &args);
LogicalType SetOperationType(ClientContext &context, const LogicalType &left, const LogicalType &right, idx_t column);

} // namespace oracle_compat
} // namespace duckdb
