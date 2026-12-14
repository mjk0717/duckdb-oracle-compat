#pragma once

#include "duckdb/common/string.hpp"

namespace duckdb {
namespace oracle_compat {

struct FormatPlan {
	const char *function;
	string mask;
	bool native;
	bool needs_today;
};

// Select the compiled DuckDB formatter where its semantics match the Oracle model.
FormatPlan PlanFormat(const string &name, const string &mask, const string &nls);

} // namespace oracle_compat
} // namespace duckdb
