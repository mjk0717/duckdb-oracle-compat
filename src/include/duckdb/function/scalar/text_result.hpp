#pragma once

#include "duckdb/common/optional.hpp"
#include "duckdb/common/types/string_type.hpp"

namespace duckdb {

// The vector executors accept optional results and set validity as they write each value.
// Keep normal builds on the original non-nullable executor specialization.
#ifdef DUCKDB_ORACLE_COMPAT
static inline optional<string_t> TextResult(string_t value) {
	if (!value.GetSize()) {
		return {};
	}
	return value;
}
#else
static inline string_t TextResult(string_t value) {
	return value;
}
#endif

} // namespace duckdb
