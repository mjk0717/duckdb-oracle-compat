#pragma once

#include "duckdb/parser/expression/comparison_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/cast_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"

namespace duckdb {
namespace oracle_compat {

inline unique_ptr<ParsedExpression> NativeCall(const char *name, unique_ptr<ParsedExpression> first = nullptr,
                                               unique_ptr<ParsedExpression> second = nullptr) {
	vector<unique_ptr<ParsedExpression>> args;
	if (first) {
		args.push_back(std::move(first));
	}
	if (second) {
		args.push_back(std::move(second));
	}
	return make_uniq<FunctionExpression>(Identifier(name), std::move(args));
}

inline string StringLiteral(const ParsedExpression &expr) {
	if (expr.GetExpressionClass() == ExpressionClass::CONSTANT) {
		auto &literal = expr.Cast<ConstantExpression>().GetLiteral();
		if (literal.kind == LiteralKind::STRING) {
			return literal.text;
		}
	}
	return {};
}

// Resolve fixed offsets once. Named zones use the native timezone overload.
inline unique_ptr<ParsedExpression> FromZone(unique_ptr<ParsedExpression> value, unique_ptr<ParsedExpression> zone) {
	auto text = StringLiteral(*zone);
	if (text.empty() || (text[0] != '+' && text[0] != '-' && !StringUtil::CharacterIsDigit(text[0]))) {
		return NativeCall("timezone", std::move(zone), std::move(value));
	}
	idx_t begin = text[0] == '+' || text[0] == '-' ? 1 : 0;
	auto colon = text.find(':');
	if (colon == string::npos || colon <= begin || colon > begin + 2 || colon + 3 != text.size() ||
	    text.find_first_not_of("0123456789", begin) != colon || !StringUtil::CharacterIsDigit(text[colon + 1]) ||
	    !StringUtil::CharacterIsDigit(text[colon + 2])) {
		throw ParserException("Invalid FROM_TZ offset");
	}
	int minutes = (text[colon + 1] - '0') * 10 + text[colon + 2] - '0';
	int hours = text[colon - 1] - '0' + (colon == begin + 2 ? 10 * (text[begin] - '0') : 0);
	int delta = (hours * 60 + minutes) * (text[0] == '-' ? -1 : 1);
	if (minutes >= 60 || delta < -12 * 60 || delta > 14 * 60) {
		throw ParserException("FROM_TZ offset out of range");
	}
	auto interval = NativeCall("to_minutes", ConstantExpression::Integer(delta));
	return NativeCall("timezone", ConstantExpression::String("UTC"),
	                  NativeCall("-", std::move(value), std::move(interval)));
}

inline unique_ptr<ParsedExpression> OracleScalar(string &name, vector<FunctionArgument> &args) {
	const auto n = args.size();
	if (n == 1) {
		auto &x = args[0].GetExpressionMutable();
		if (name == "lnnvl") {
			return make_uniq<ComparisonExpression>(ExpressionType::COMPARE_DISTINCT_FROM, std::move(x),
			                                       ConstantExpression::Boolean(true));
		}
		if (name == "to_binary_float" || name == "to_binary_double") {
			return make_uniq<CastExpression>(name == "to_binary_float" ? LogicalType::FLOAT : LogicalType::DOUBLE,
			                                 std::move(x));
		}
		if (name == "sys_extract_utc") {
			return NativeCall("timezone", ConstantExpression::String("UTC"),
			                  make_uniq<CastExpression>(LogicalType::TIMESTAMP_TZ, std::move(x)));
		}
		if (name == "compose") {
			name = "nfc_normalize";
		} else if (name == "lengthb") {
			name = "strlen";
		} else if (name == "lengthc" || name == "length4") {
			name = "length";
		} else if (name == "hextoraw") {
			name = "unhex";
		} else if (name == "rawtohex") {
			name = "hex";
		} else if (name == "nls_upper" || name == "nls_lower" || name == "nls_initcap") {
			name.erase(0, 4);
		}
	} else if (n == 2) {
		auto &x = args[0].GetExpressionMutable();
		auto &y = args[1].GetExpressionMutable();
		if (name == "json_query") {
			name = "json_extract";
		} else if (name == "lpad" || name == "rpad") {
			args.emplace_back(ConstantExpression::String(" "));
		} else if (name == "replace") {
			args.emplace_back(ConstantExpression::Null());
		} else if (name == "bitand") {
			return NativeCall("&", make_uniq<CastExpression>(LogicalType::BIGINT, NativeCall("trunc", std::move(x))),
			                  make_uniq<CastExpression>(LogicalType::BIGINT, NativeCall("trunc", std::move(y))));
		} else if (name == "from_tz") {
			return FromZone(std::move(x), std::move(y));
		} else if (name == "sys_context" && StringUtil::CIEquals(StringLiteral(*x), "USERENV")) {
			auto key = StringUtil::Upper(StringLiteral(*y));
			if (key == "CURRENT_SCHEMA") {
				return NativeCall("current_schema");
			}
			if (key == "DB_NAME") {
				return NativeCall("current_database");
			}
			if (key == "CURRENT_USER" || key == "SESSION_USER" || key == "AUTHENTICATED_IDENTITY") {
				return NativeCall("current_user");
			}
			throw ParserException("Unsupported USERENV attribute in SYS_CONTEXT");
		}
	} else if (n == 0 && name == "sys_guid") {
		return make_uniq<CastExpression>(LogicalType::BLOB, NativeCall("uuid"));
	}
	if (name == "to_nchar") {
		name = "to_char";
	} else if (name == "substrc" || name == "substr4") {
		name = "substr";
	} else if (name == "instrc" || name == "instr4") {
		name = "instr";
	}
	if ((name == "instr" && n >= 3) || name == "instrb" || name == "substrb") {
		if (n == 2) {
			args.emplace_back(ConstantExpression::Integer(name == "substrb" ? NumericLimits<int64_t>::Maximum() : 1));
		}
		if (args.size() == 3 && name != "substrb") {
			args.emplace_back(ConstantExpression::Integer(1));
		}
		name = "__ora_" + name;
	}
	return nullptr;
}

} // namespace oracle_compat
} // namespace duckdb
