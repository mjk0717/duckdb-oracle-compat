#pragma once

#include "duckdb/common/types/cast_helpers.hpp"
#include "duckdb/common/vector_operations/unary_executor.hpp"
#include "duckdb/function/built_in_functions.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"

namespace duckdb {
namespace oracle_compat {

template <class MODEL>
struct FormatData : public FunctionData {
	explicit FormatData(BindScalarFunctionInput &input)
	    : mask(input.GetNonNullConstant(1).GetValue<string>()), nls(input.GetNonNullConstant(2).GetValue<string>()),
	      model(mask, nls) {
	}

	string mask;
	string nls;
	MODEL model;

	unique_ptr<FunctionData> Copy() const override {
		return make_uniq<FormatData>(*this);
	}

	bool Equals(const FunctionData &other_p) const override {
		const auto &other = other_p.Cast<FormatData>();
		return mask == other.mask && nls == other.nls;
	}

	static const MODEL &Get(ExpressionState &state) {
		return state.expr.Cast<BoundFunctionExpression>().BindInfo()->Cast<FormatData>().model;
	}

	static unique_ptr<FunctionData> Bind(BindScalarFunctionInput &input) {
		return make_uniq<FormatData>(input);
	}
};

inline string FormatParameter(string nls, const string &key, const string &fallback) {
	if (nls.empty() || nls == "DEFAULT") {
		return fallback;
	}
	auto pos = nls.find('=');
	auto name = nls.substr(0, pos);
	StringUtil::Trim(name);
	if (pos == string::npos || !StringUtil::CIEquals(name, key)) {
		throw InvalidInputException("Expected %s in Oracle format parameters", key);
	}
	auto value = nls.substr(pos + 1);
	StringUtil::Trim(value);
	if (value.size() >= 2 && value.front() == '\'' && value.back() == '\'') {
		value = value.substr(1, value.size() - 2);
	}
	return value;
}

void RegisterNumberFormat(BuiltinFunctions &loader);

} // namespace oracle_compat
} // namespace duckdb
