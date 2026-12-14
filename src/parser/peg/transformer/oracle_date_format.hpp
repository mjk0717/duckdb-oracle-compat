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

// A literal has one known scale. Use the same target for conversion and error-tolerant conversion.
inline LogicalType LiteralNumberType(const string &text) {
	auto end = text.find_last_not_of(" \t\r\n") + 1;
	auto e = text.find_first_of("eE");
	auto point = text.find('.');
	auto whole_end = MinValue(end, e);
	int64_t places = point < whole_end ? NumericCast<int64_t>(whole_end - point - 1) : 0;
	if (e < end) {
		auto i = e + 1;
		bool negative = i < end && text[i] == '-';
		if (i < end && (negative || text[i] == '+')) {
			i++;
		}
		int64_t exponent = 0;
		while (i < end && StringUtil::CharacterIsDigit(text[i]) && exponent < 1000) {
			exponent = exponent * 10 + (text[i++] - '0');
		}
		places += negative ? exponent : -exponent;
	}
	return LogicalType::DECIMAL(18, NumericCast<uint8_t>(MaxValue<int64_t>(0, MinValue<int64_t>(18, places))));
}

inline unique_ptr<ParsedExpression> DateCall(string name, vector<FunctionArgument> &args) {
	bool attempt = StringUtil::StartsWith(name, "__ora_nullable_");
	if (attempt) {
		name = "to_" + name.substr(strlen("__ora_nullable_"));
	}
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
		if (name == "to_number") {
			if (input->GetExpressionClass() == ExpressionClass::CONSTANT) {
				const auto &literal = input->Cast<ConstantExpression>().GetLiteral();
				if (literal.kind == LiteralKind::STRING) {
					auto target = LiteralNumberType(literal.text);
					return make_uniq<CastExpression>(target, std::move(input), attempt);
				}
			}
			if (attempt) {
				return make_uniq<CastExpression>(LogicalType::DECIMAL(18, 3), std::move(input), true);
			}
			vector<unique_ptr<ParsedExpression>> children;
			children.push_back(std::move(input));
			return make_uniq<FunctionExpression>(Identifier("__ora_number"), std::move(children));
		}
		if (name == "to_timestamp_tz") {
			return make_uniq<CastExpression>(LogicalType::TIMESTAMP_TZ, std::move(input), attempt);
		}
		if (name == "to_date") {
			return DateSeconds(std::move(input), attempt);
		}
		if (name == "to_char") {
			vector<unique_ptr<ParsedExpression>> children;
			children.push_back(std::move(input));
			return make_uniq<FunctionExpression>(Identifier("__ora_text"), std::move(children));
		}
		return make_uniq<CastExpression>(LogicalType::TIMESTAMP, std::move(input), attempt);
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
	if (name == "to_number") {
		vector<unique_ptr<ParsedExpression>> children;
		children.push_back(make_uniq<CastExpression>(LogicalType::VARCHAR, std::move(input)));
		children.push_back(ConstantExpression::String(mask));
		children.push_back(ConstantExpression::String(nls.empty() ? "DEFAULT" : nls));
		return make_uniq<FunctionExpression>(Identifier(attempt ? "__ora_try_number" : "__ora_parse_number"),
		                                     std::move(children));
	}
	const bool zoned = name == "to_timestamp_tz";
	if (zoned) {
		if (!StringUtil::EndsWith(StringUtil::Upper(mask), "TZH:TZM")) {
			throw ParserException("TO_TIMESTAMP_TZ requires a trailing TZH:TZM");
		}
		mask.resize(mask.size() - 7);
	}
	auto plan = PlanFormat(zoned ? "to_timestamp" : name, mask, nls);
	if (zoned) {
		plan.mask += "%z";
	}
	vector<unique_ptr<ParsedExpression>> children;
	if (name == "to_date" || name == "to_timestamp" || zoned) {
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
	if (attempt) {
		if (name == "to_date") {
			plan.function = plan.needs_today ? "__ora_nullable_date_now" : "__ora_nullable_date";
		} else {
			plan.function = "try_strptime";
		}
	}
	return make_uniq<FunctionExpression>(Identifier(plan.function), std::move(children));
}

} // namespace oracle_compat
} // namespace duckdb
