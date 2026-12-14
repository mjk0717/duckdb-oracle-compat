#pragma once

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

// Translate once before binding. strptime and strftime compile a constant format into their bind data.
inline string DateFormat(const string &format, bool output) {
	static const pair<string, string> fields[] = {
	    {"YYYY", "%Y"}, {"IYYY", "%G"}, {"HH24", "%H"}, {"HH12", "%I"}, {"MONTH", "%B"}, {"MON", "%b"}, {"DDD", "%j"},
	    {"DAY", "%A"},  {"DY", "%a"},   {"DD", "%d"},   {"MM", "%m"},   {"YY", "%y"},    {"HH", "%I"},  {"MI", "%M"},
	    {"SS", "%S"},   {"AM", "%p"},   {"PM", "%p"},   {"IW", "%V"},   {"FF6", "%f"},   {"FF3", "%g"}, {"FF", "%f"}};
	const auto upper = StringUtil::Upper(format);
	string result;
	bool quoted = false;
	for (idx_t i = 0; i < format.size();) {
		auto c = format[i];
		if (c == '"') {
			quoted = !quoted;
			i++;
			continue;
		}
		if (quoted || !StringUtil::CharacterIsAlpha(c)) {
			if (c == '%')
				result += '%';
			result += c;
			i++;
			continue;
		}
		bool match = false;
		for (const auto &field : fields) {
			if (upper.compare(i, field.first.size(), field.first) != 0)
				continue;
			if (field.first == "FF" && i + 2 < format.size() && StringUtil::CharacterIsDigit(format[i + 2])) {
				throw ParserException("Use FF3 or FF6 for fractional seconds");
			}
			if (output &&
			    (field.first == "MON" || field.first == "MONTH" || field.first == "DAY" || field.first == "DY")) {
				throw ParserException("Localized date names are not supported by Oracle TO_CHAR");
			}
			result += field.second;
			i += field.first.size();
			match = true;
			break;
		}
		if (!match)
			throw ParserException("Unsupported Oracle datetime format near '%s'", format.substr(i));
	}
	if (quoted)
		throw ParserException("Unclosed quoted text in Oracle datetime format");
	return result;
}

inline unique_ptr<ParsedExpression> DateCall(const string &name, vector<FunctionArgument> &args) {
	if (args.empty() || args.size() > 2 || args[0].HasName() || (args.size() == 2 && args[1].HasName())) {
		throw ParserException("Expected a datetime value and optional constant format in %s", name);
	}
	auto input = std::move(args[0].GetExpressionMutable());
	unique_ptr<ParsedExpression> result;
	if (args.size() == 1) {
		if (name == "to_date") {
			return DateSeconds(std::move(input));
		}
		result = make_uniq<CastExpression>(name == "to_char" ? LogicalType::VARCHAR : LogicalType::TIMESTAMP,
		                                   std::move(input));
	} else {
		auto &fmt = args[1].GetExpression();
		if (fmt.GetExpressionClass() != ExpressionClass::CONSTANT) {
			throw ParserException("Oracle datetime format must be a constant string");
		}
		const auto &literal = fmt.Cast<ConstantExpression>().GetLiteral();
		if (literal.IsNull())
			return ConstantExpression::Null();
		if (literal.kind != LiteralKind::STRING)
			throw ParserException("Oracle datetime format must be a string");
		vector<unique_ptr<ParsedExpression>> children;
		children.push_back(std::move(input));
		children.push_back(ConstantExpression::String(DateFormat(literal.text, name == "to_char")));
		result =
		    make_uniq<FunctionExpression>(Identifier(name == "to_char" ? "strftime" : "strptime"), std::move(children));
	}
	if (name == "to_date")
		return DateSeconds(std::move(result));
	return result;
}

} // namespace oracle_compat
} // namespace duckdb
