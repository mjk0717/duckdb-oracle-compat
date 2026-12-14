#pragma once

#include "duckdb/parser/oracle_format.hpp"
#include "duckdb/parser/expression/cast_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/expression/type_expression.hpp"

namespace duckdb {
namespace oracle_compat {

inline bool DateTypeName(const LogicalType &type) {
	if (type.id() != LogicalTypeId::UNBOUND)
		return false;
	const auto &expression = UnboundType::GetTypeExpression(type);
	if (expression->GetExpressionClass() != ExpressionClass::TYPE)
		return false;
	const auto &name = expression->Cast<TypeExpression>().GetQualifiedName();
	return name.Path().size() == 1 && name.Name() == "date";
}

inline unique_ptr<ParsedExpression> DateSeconds(unique_ptr<ParsedExpression> timestamp, bool try_cast = false) {
	vector<unique_ptr<ParsedExpression>> args;
	args.push_back(std::move(timestamp));
	return make_uniq<FunctionExpression>(Identifier(try_cast ? "__ora_try_date" : "__ora_date"), std::move(args));
}

inline unique_ptr<ParsedExpression> DateCall(const string &name, vector<FunctionArgument> &args) {
	if (args.empty() || args.size() > 3) {
		throw ParserException("Expected a value, optional format and optional NLS parameters in %s", name);
	}
	for (auto &arg : args) {
		if (arg.HasName()) {
			throw ParserException("Expected positional arguments in %s", name);
		}
	}
	auto input = std::move(args[0].GetExpressionMutable());
	if (args.size() == 1) {
		if (name == "to_date") {
			return DateSeconds(std::move(input));
		}
		return make_uniq<CastExpression>(name == "to_char" ? LogicalType::VARCHAR : LogicalType::TIMESTAMP,
		                                 std::move(input));
	}
	string mask, nls;
	for (idx_t i = 1; i < args.size(); i++) {
		auto &arg = args[i].GetExpression();
		if (arg.GetExpressionClass() != ExpressionClass::CONSTANT) {
			throw ParserException("Oracle format and NLS parameters must be constant strings");
		}
		auto &literal = arg.Cast<ConstantExpression>().GetLiteral();
		if (literal.IsNull()) {
			return ConstantExpression::Null();
		}
		if (literal.kind != LiteralKind::STRING) {
			throw ParserException("Oracle format and NLS parameters must be strings");
		}
		(i == 1 ? mask : nls) = literal.text;
	}
	auto plan = PlanFormat(name, mask, nls);
	vector<unique_ptr<ParsedExpression>> children;
	if (name == "to_date" || name == "to_timestamp") {
		input = make_uniq<CastExpression>(LogicalType::VARCHAR, std::move(input));
	} else if (input->GetExpressionClass() == ExpressionClass::CONSTANT &&
	           input->Cast<ConstantExpression>().GetLiteral().kind == LiteralKind::STRING &&
	           strcmp(plan.function, "__ora_format_number") != 0) {
		// Both argument orders of strftime accept a string literal as the format.
		input = make_uniq<CastExpression>(LogicalType::TIMESTAMP, std::move(input));
	}
	children.push_back(std::move(input));
	children.push_back(ConstantExpression::String(plan.mask));
	if (!plan.native) {
		children.push_back(ConstantExpression::String(nls.empty() ? "DEFAULT" : nls));
	}
	if (plan.needs_today) {
		// Resolve at execution, including when the statement was prepared in a different month.
		vector<unique_ptr<ParsedExpression>> empty;
		children.push_back(make_uniq<FunctionExpression>(Identifier("current_localtimestamp"), std::move(empty)));
	}
	return make_uniq<FunctionExpression>(Identifier(plan.function), std::move(children));
}

} // namespace oracle_compat
} // namespace duckdb
