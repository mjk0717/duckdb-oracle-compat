#include "duckdb/planner/oracle_cast.hpp"

#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/common/types/decimal.hpp"
#include "duckdb/parser/literal.hpp"
#include "duckdb/planner/expression/bound_cast_expression.hpp"
#include "duckdb/planner/expression/bound_constant_expression.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"

namespace duckdb {
namespace oracle_compat {

// Keep the native numeric resolver and reject cross-group casts before a projection can be inserted.
LogicalType SetOperationType(ClientContext &context, const LogicalType &left, const LogicalType &right, idx_t column) {
	if (left.id() != right.id() && !(left.IsNumeric() && right.IsNumeric())) {
		if ((left.id() == LogicalTypeId::VARCHAR && (right.IsNumeric() || right.IsTemporal())) ||
		    (right.id() == LogicalTypeId::VARCHAR && (left.IsNumeric() || left.IsTemporal())) ||
		    (left.IsNumeric() && right.IsTemporal()) || (right.IsNumeric() && left.IsTemporal())) {
			throw BinderException("Incompatible Oracle set operation types in column %llu (%s and %s). "
			                      "Use an explicit CAST to the same type group.",
			                      column + 1, left.ToString(), right.ToString());
		}
	}
	return LogicalType::ForceMaxLogicalType(context, left, right);
}

// Parse only a constant operand. Casting the string to the other operand's integer type would round '1.4' to 1.
// Normalize decimal exponents before asking DuckDB to pick an exact numeric literal type.
void NumericLiteral(unique_ptr<Expression> &expr) {
	if (expr->GetReturnType().id() != LogicalTypeId::VARCHAR) {
		return;
	}
	auto &source =
	    BoundCastExpression::IsCast(*expr) ? BoundCastExpression::Child(expr->Cast<BoundFunctionExpression>()) : *expr;
	if (source.GetExpressionClass() != ExpressionClass::BOUND_CONSTANT ||
	    source.GetReturnType().id() != LogicalTypeId::VARCHAR) {
		return;
	}
	const auto &value = source.Cast<BoundConstantExpression>().GetValue();
	if (value.IsNull()) {
		return;
	}
	auto text = StringValue::Get(value);
	StringUtil::Trim(text);
	const bool negative = !text.empty() && text[0] == '-';
	idx_t i = negative || (!text.empty() && text[0] == '+') ? 1 : 0;
	string digits;
	while (i < text.size() && StringUtil::CharacterIsDigit(text[i])) {
		digits += text[i++];
	}
	auto point = NumericCast<int64_t>(digits.size());
	if (i < text.size() && text[i] == '.') {
		i++;
		while (i < text.size() && StringUtil::CharacterIsDigit(text[i])) {
			digits += text[i++];
		}
	}
	if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
		i++;
		const bool minus = i < text.size() && text[i] == '-';
		if (minus || (i < text.size() && text[i] == '+')) {
			i++;
		}
		int64_t exponent = 0;
		const auto start = i;
		while (i < text.size() && StringUtil::CharacterIsDigit(text[i])) {
			if (exponent > 1000) {
				throw BinderException(*expr, "Oracle numeric literal exponent out of range");
			}
			exponent = exponent * 10 + (text[i++] - '0');
		}
		if (start == i) {
			throw BinderException(*expr, "Invalid Oracle numeric exponent");
		}
		point += minus ? -exponent : exponent;
	}
	if (digits.empty() || i != text.size()) {
		throw BinderException(*expr, "Invalid Oracle numeric literal '%s'", text);
	}
	const auto first = digits.find_first_not_of('0');
	if (first == string::npos) {
		digits = "0";
		point = 1;
	} else {
		point -= NumericCast<int64_t>(first);
		digits = digits.substr(first, digits.find_last_not_of('0') - first + 1);
	}
	const auto length = NumericCast<int64_t>(digits.size());
	const auto width = MaxValue(point, length) - MinValue<int64_t>(0, point);
	if (width > Decimal::MAX_WIDTH_INT64) {
		throw BinderException(*expr, "Oracle implicit numeric conversion exceeds 18 digits. Use an explicit CAST.");
	}
	if (point <= 0) {
		digits = "." + string(NumericCast<idx_t>(-point), '0') + digits;
	} else if (point < length) {
		digits.insert(NumericCast<idx_t>(point), ".");
	} else {
		digits.append(NumericCast<idx_t>(point - length), '0');
	}
	auto number = Literal::Number(negative ? "-" + digits : digits).ToValue();
	expr = make_uniq<BoundConstantExpression>(std::move(number), expr->GetAlias(), expr->GetQueryLocation());
}

void NumericComparison(unique_ptr<Expression> &left, unique_ptr<Expression> &right) {
	if (left->GetReturnType().id() == LogicalTypeId::VARCHAR && right->GetReturnType().IsNumeric()) {
		NumericLiteral(left);
	} else if (right->GetReturnType().id() == LogicalTypeId::VARCHAR && left->GetReturnType().IsNumeric()) {
		NumericLiteral(right);
	}
}

void Arithmetic(const Identifier &name, vector<unique_ptr<Expression>> &args) {
	if (args.empty() || args.size() > 2 ||
	    (args.front()->GetReturnType().id() != LogicalTypeId::VARCHAR &&
	     args.back()->GetReturnType().id() != LogicalTypeId::VARCHAR) ||
	    (name != "+" && name != "-" && name != "*" && name != "/" && name != "%")) {
		return;
	}
	if (args.size() == 2 && (name == "+" || name == "-") && args[0]->GetReturnType().id() == LogicalTypeId::DATE) {
		NumericLiteral(args[1]);
		return;
	}
	if (args.size() == 2 && name == "+" && args[1]->GetReturnType().id() == LogicalTypeId::DATE) {
		NumericLiteral(args[0]);
		return;
	}
	for (auto &arg : args) {
		const auto &type = arg->GetReturnType();
		if (type.id() != LogicalTypeId::VARCHAR && !type.IsNumeric() && type.id() != LogicalTypeId::SQLNULL) {
			return;
		}
	}
	for (auto &arg : args) {
		NumericLiteral(arg);
	}
}

} // namespace oracle_compat
} // namespace duckdb
