#include "duckdb/planner/oracle_cast.hpp"

#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/common/types/decimal.hpp"
#include "duckdb/execution/expression_executor.hpp"
#include "duckdb/function/function_binder.hpp"
#include "duckdb/parser/literal.hpp"
#include "duckdb/parser/oracle_interval.hpp"
#include "duckdb/planner/expression/bound_cast_expression.hpp"
#include "duckdb/planner/expression/bound_comparison_expression.hpp"
#include "duckdb/planner/expression/bound_conjunction_expression.hpp"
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

// HypotheticalRank emits this two-term COUNT filter for a single key with NULLS LAST.
// Wait until binding to check the key type and the casts chosen for both comparisons.
void SimplifyCumeDistFilter(unique_ptr<Expression> &filter) {
	using E = ExpressionType;
	using Comparison = BoundComparisonExpression;
	auto &terms = filter->Cast<BoundConjunctionExpression>().GetChildrenMutable();
	if (terms.size() != 2 || terms[1]->GetExpressionType() != E::COMPARE_NOT_DISTINCT_FROM) {
		return;
	}
	const auto op = terms[0]->GetExpressionType();
	if (op != E::COMPARE_LESSTHAN && op != E::COMPARE_GREATERTHAN) {
		return;
	}
	auto &order = terms[0]->Cast<BoundFunctionExpression>();
	const auto &peer = terms[1]->Cast<BoundFunctionExpression>();
	const auto &key = Comparison::Left(order);
	const auto &target = Comparison::Right(order);
	if (!key.GetReturnType().IsIntegral() || key.GetReturnType() != target.GetReturnType() || key.IsVolatile() ||
	    key.HasParameter() || key.HasSubquery() || !key.Equals(Comparison::Left(peer)) ||
	    !target.Equals(Comparison::Right(peer))) {
		return;
	}
	if (BoundCastExpression::IsCast(key) &&
	    !BoundCastExpression::SourceType(key.Cast<BoundFunctionExpression>()).IsIntegral()) {
		return;
	}
	// The binder may wrap an integer literal in a cast to the key type. TRY_CAST can produce NULL.
	if (BoundCastExpression::IsCast(target) && BoundCastExpression::IsTryCast(target.Cast<BoundFunctionExpression>())) {
		return;
	}
	const auto &literal = BoundCastExpression::IsCast(target)
	                          ? BoundCastExpression::Child(target.Cast<BoundFunctionExpression>())
	                          : target;
	if (literal.GetExpressionClass() != ExpressionClass::BOUND_CONSTANT || !literal.GetReturnType().IsIntegral() ||
	    literal.Cast<BoundConstantExpression>().GetValue().IsNull()) {
		return;
	}
	// A NULL key cannot tie a non-NULL target and is still excluded by FILTER.
	Comparison::SetType(order,
	                    op == E::COMPARE_LESSTHAN ? E::COMPARE_LESSTHANOREQUALTO : E::COMPARE_GREATERTHANOREQUALTO);
	auto inclusive = std::move(terms[0]);
	filter = std::move(inclusive);
}

void Arithmetic(const Identifier &name, vector<unique_ptr<Expression>> &args) {
	if (args.empty() || args.size() > 2 ||
	    (args.front()->GetReturnType().id() != LogicalTypeId::VARCHAR &&
	     args.back()->GetReturnType().id() != LogicalTypeId::VARCHAR) ||
	    (name != "+" && name != "-" && name != "*" && name != "/" && name != "%")) {
		return;
	}
	if (args.size() == 2 && (name == "+" || name == "-") && args[0]->GetReturnType().IsTemporal()) {
		NumericLiteral(args[1]);
		return;
	}
	if (args.size() == 2 && name == "+" && args[1]->GetReturnType().IsTemporal()) {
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

static void BindUnary(ClientContext &context, unique_ptr<Expression> &arg, const char *name) {
	vector<unique_ptr<Expression>> children;
	children.push_back(std::move(arg));
	FunctionBinder binder(context);
	arg = binder.BindScalarFunction(Identifier::DefaultSchema(), Identifier(name), std::move(children));
}

static void TextArgument(ClientContext &context, unique_ptr<Expression> &arg) {
	const auto &type = arg->GetReturnType();
	if (type.id() == LogicalTypeId::DECIMAL && DecimalType::GetScale(type)) {
		BindUnary(context, arg, "__ora_text");
	} else if (type.IsNumeric() || type.IsTemporal()) {
		arg = BoundCastExpression::AddCastToType(context, std::move(arg), LogicalType::VARCHAR);
	}
}

static void PositionArgument(ClientContext &context, unique_ptr<Expression> &arg, const LogicalType &target) {
	if (arg->GetReturnType().id() == LogicalTypeId::VARCHAR) {
		NumericLiteral(arg);
	}
	const auto &type = arg->GetReturnType();
	if (type == target || (!type.IsNumeric() && type.id() != LogicalTypeId::VARCHAR)) {
		return;
	}
	// Integer casts round fractional inputs in DuckDB. Oracle's string positions truncate toward zero.
	if (type.IsFloating() || (type.id() == LogicalTypeId::DECIMAL && DecimalType::GetScale(type))) {
		BindUnary(context, arg, "trunc");
	}
	arg = BoundCastExpression::AddCastToType(context, std::move(arg), target);
}

// Coerce only positional arguments in the specified text functions. Other overloads, including
// LENGTH(list), retain their input types. A VARCHAR source needs no extra expression.
void TextArguments(ClientContext &context, const Identifier &name, vector<unique_ptr<Expression>> &args) {
	const auto n = args.size();
	if (n > 1 && (name == "greatest" || name == "least")) {
		// Constant arguments can follow the first argument's comparison domain without
		// introducing per-row parsing or converting an entire column to text.
		for (auto &arg : args) {
			if (arg->GetReturnType().IsNumeric() && !arg->IsFoldable()) {
				return;
			}
		}
		const auto &first = args.front()->GetReturnType();
		if (first.id() == LogicalTypeId::VARCHAR) {
			for (idx_t i = 1; i < n; i++) {
				if (args[i]->GetReturnType().IsNumeric()) {
					TextArgument(context, args[i]);
				}
			}
		} else if (first.IsNumeric()) {
			for (idx_t i = 1; i < n; i++) {
				NumericLiteral(args[i]);
			}
		}
		return;
	}
	if (n == 3 && (name == "lpad" || name == "rpad")) {
		TextArgument(context, args[0]);
		PositionArgument(context, args[1], LogicalType::INTEGER);
		TextArgument(context, args[2]);
		return;
	}
	if ((n == 2 || n == 3) && (name == "substr" || name == "__ora_substrb")) {
		TextArgument(context, args[0]);
		for (idx_t i = 1; i < n; i++) {
			PositionArgument(context, args[i], LogicalType::BIGINT);
		}
		return;
	}
	if (n == 4 && (name == "__ora_instr" || name == "__ora_instrb")) {
		TextArgument(context, args[0]);
		TextArgument(context, args[1]);
		PositionArgument(context, args[2], LogicalType::BIGINT);
		PositionArgument(context, args[3], LogicalType::BIGINT);
		return;
	}
	if ((n == 1 && (name == "length" || name == "strlen" || name == "upper" || name == "lower" || name == "initcap" ||
	                name == "ascii" || name == "asciistr" || name == "unistr")) ||
	    (n <= 2 && (name == "trim" || name == "ltrim" || name == "rtrim" || name == "__ora_trim" ||
	                name == "__ora_ltrim" || name == "__ora_rtrim")) ||
	    (n == 2 && name == "instr") || (n == 3 && (name == "replace" || name == "translate"))) {
		for (auto &arg : args) {
			TextArgument(context, arg);
		}
	}
}

// Oracle uses a numeric position where the four-argument DuckDB overload takes constant text options.
// Keep the native overload for option strings, including foldable expressions such as 'g' || 'i'.
const char *RegexpFunction(ClientContext &context, const Identifier &name, vector<unique_ptr<Expression>> &args) {
	const bool replace = name == "regexp_replace";
	const bool instr = name == "regexp_instr";
	const bool substr = name == "regexp_substr";
	const bool like = name == "regexp_like";
	if (!replace && !instr && !substr && !like && name != "regexp_count") {
		return nullptr;
	}
	if (replace && args.size() == 4 && args[3]->GetReturnType().id() == LogicalTypeId::VARCHAR &&
	    args[3]->IsFoldable()) {
		Value value;
		if (ExpressionExecutor::TryEvaluateScalar(context, *args[3], value) && !value.IsNull()) {
			auto text = StringValue::Get(value);
			StringUtil::Trim(text);
			if (!text.empty() && StringUtil::CharacterIsAlpha(text[0])) {
				return nullptr;
			}
		}
	}
	// Coerce text positions, occurrences, return options and group numbers once in the bound plan.
	const idx_t flags = like ? 2 : instr || replace ? 5 : substr ? 4 : 3;
	for (idx_t i = 0; i < args.size(); i++) {
		const bool text = i < 2 || (replace && i == 2) || i == flags;
		const auto &type = args[i]->GetReturnType();
		if (text && type.IsNumeric()) {
			TextArgument(context, args[i]);
		} else if (!text && type.id() == LogicalTypeId::VARCHAR) {
			args[i] = BoundCastExpression::AddCastToType(context, std::move(args[i]), LogicalType::DOUBLE);
		}
	}
	return replace ? "__ora_regexp_replace" : nullptr;
}

// A whole number of a single fixed unit needs no floating point scaling. This also
// normalizes hours/minutes/seconds beyond one day for EXTRACT(DAY FROM ...).
static const char *WholeDurationUnit(const interval_t &value) {
	if (value.months) {
		return nullptr;
	}
	if (value.days) {
		return value.days == 1 && !value.micros ? "day" : nullptr;
	}
	switch (value.micros) {
	case Interval::MICROS_PER_HOUR:
		return "hour";
	case Interval::MICROS_PER_MINUTE:
		return "minute";
	case Interval::MICROS_PER_SEC:
		return "second";
	default:
		return nullptr;
	}
}

// Preserve native DATE + INTEGER, DATE - DATE and TIMESTAMP differences. A second-resolution
// timestamp represents an Oracle DATE that has a time of day.
const char *TemporalFunction(ClientContext &context, const Identifier &name, bool is_operator,
                             vector<unique_ptr<Expression>> &args) {
	using Id = LogicalTypeId;
	if (!is_operator && args.size() == 4 && name == "width_bucket") {
		// Casting text directly to the integer bounds would round fractional measures.
		if (!args[0]->GetReturnType().IsTemporal() && !args[1]->GetReturnType().IsTemporal() &&
		    !args[2]->GetReturnType().IsTemporal()) {
			for (idx_t i = 0; i < 3; i++) {
				NumericLiteral(args[i]);
				if (args[i]->GetReturnType().id() == Id::VARCHAR) {
					args[i] = BoundCastExpression::AddCastToType(context, std::move(args[i]), LogicalType::DOUBLE);
				}
			}
		}
		return nullptr;
	}
	if (!is_operator && args.size() == 3 && name == "__ora_format_date") {
		auto type = args[0]->GetReturnType().id();
		if (type == Id::TIMESTAMP_NS) {
			return "__ora_format_ns";
		}
		if (type == Id::TIMESTAMP_TZ || type == Id::TIMESTAMP_TZ_NS) {
			args[0] = BoundCastExpression::AddCastToType(context, std::move(args[0]), LogicalType::TIMESTAMP);
		}
		return nullptr;
	}
	if (!is_operator && args.size() == 3 && name == "__ora_format_number") {
		NumericLiteral(args[0]);
		return nullptr;
	}
	if (!is_operator && args.size() == 4 && name == "__ora_between_ym" && args[0]->GetReturnType().id() == Id::DATE &&
	    args[1]->GetReturnType().id() == Id::DATE) {
		return "__ora_between_dates_ym";
	}
	if (!is_operator && args.size() == 4 && name == "__ora_between_ds" &&
	    (args[0]->GetReturnType().id() == Id::TIMESTAMP_TZ || args[1]->GetReturnType().id() == Id::TIMESTAMP_TZ)) {
		return "__ora_between_instants";
	}
	if (args.empty() || args.size() > 2) {
		return nullptr;
	}
	auto left = args[0]->GetReturnType().id();
	auto is_date = [](Id id) {
		return id == Id::DATE || id == Id::TIMESTAMP_SEC;
	};
	auto is_datetime = [&](Id id) {
		return is_date(id) || id == Id::TIMESTAMP || id == Id::TIMESTAMP_TZ;
	};
	if (!is_operator) {
		if (name == "trunc") {
			if (left == Id::TIMESTAMP_NS) {
				return "__ora_trunc_ns";
			}
			if (left == Id::TIMESTAMP_MS) {
				return "__ora_trunc";
			}
			if (left == Id::VARCHAR) {
				// An alphabetic unit disambiguates TRUNC('2024-02-29','MM') from TRUNC('123.45','1').
				if (args.size() == 2 && args[1]->GetReturnType().id() == Id::VARCHAR && args[1]->IsFoldable()) {
					Value unit;
					if (ExpressionExecutor::TryEvaluateScalar(context, *args[1], unit) && !unit.IsNull()) {
						auto &text = StringValue::Get(unit);
						if (!text.empty() && StringUtil::CharacterIsAlpha(text[0])) {
							args[0] =
							    BoundCastExpression::AddCastToType(context, std::move(args[0]), LogicalType::TIMESTAMP);
							return "__ora_trunc";
						}
					}
				}
				NumericLiteral(args[0]);
			}
		}
		if (args.size() == 1 && (name == "__ora_date" || name == "__ora_try_date")) {
			// Do not round nanoseconds to microseconds before truncating the time of day.
			if (left == Id::TIMESTAMP_NS) {
				return name == "__ora_date" ? "__ora_date_ns" : "__ora_try_date_ns";
			}
			if (left != Id::TIMESTAMP) {
				args[0] = BoundCastExpression::AddCastToType(context, std::move(args[0]), LogicalType::TIMESTAMP,
				                                             name == "__ora_try_date");
			}
			return nullptr;
		}
		if (args.size() == 2 && left == Id::DATE && name == "add_months") {
			return "__ora_add_date_months";
		}
		if (args.size() == 2 && args[0]->GetReturnType().IsIntegral()) {
			if (name == "numtodsinterval") {
				return "__ora_whole_ds";
			}
			if (name == "numtoyminterval" && args[1]->GetReturnType().id() == Id::VARCHAR &&
			    args[1]->GetExpressionClass() == ExpressionClass::BOUND_CONSTANT) {
				const auto &unit = args[1]->Cast<BoundConstantExpression>().GetValue();
				if (unit.IsNull()) {
					return nullptr;
				}
				auto text = StringValue::Get(unit);
				StringUtil::Trim(text);
				const auto field = IntervalField(text);
				if (field == Field::MONTH || field == Field::YEAR) {
					args.pop_back();
					return field == Field::YEAR ? "__ora_whole_years" : "__ora_whole_months";
				}
			}
		}
		// DuckDB can select a nanosecond overload for second-resolution timestamps. That would
		// restrict extraction to 1677-2262, far narrower than the Oracle DATE range.
		if (left == Id::TIMESTAMP_SEC && name == "strftime") {
			args[0] = BoundCastExpression::AddCastToType(context, std::move(args[0]), LogicalType::TIMESTAMP);
		}
		if (args.back()->GetReturnType().id() == Id::TIMESTAMP_SEC &&
		    (name == "date_part" || name == "datepart" || name == "year" || name == "month" || name == "day" ||
		     name == "yearweek" || name == "week" || name == "quarter" || name == "date_trunc" || name == "datetrunc" ||
		     name == "hour" || name == "minute" || name == "second" || name == "dayofyear" || name == "dayofweek" ||
		     name == "isodow" || name == "isoyear" || name == "strftime")) {
			args.back() = BoundCastExpression::AddCastToType(context, std::move(args.back()), LogicalType::TIMESTAMP);
		}
		if (is_datetime(left)) {
			if (name == "last_day" && left != Id::DATE) {
				return "__ora_last_day";
			}
			if (name == "trunc" || name == "round") {
				return name == "trunc" ? "__ora_trunc" : "__ora_round";
			}
		}
		return nullptr;
	}
	if (args.size() != 2) {
		return nullptr;
	}
	auto right = args[1]->GetReturnType().id();
	if (left == Id::INTERVAL || right == Id::INTERVAL) {
		if (name == "*" && (args[0]->GetReturnType().IsIntegral() || args[1]->GetReturnType().IsIntegral())) {
			auto index = left == Id::INTERVAL ? 0U : 1U;
			auto &interval = args[index];
			if (interval->IsFoldable()) {
				Value value;
				if (ExpressionExecutor::TryEvaluateScalar(context, *interval, value) && !value.IsNull()) {
					auto unit = WholeDurationUnit(value.GetValue<interval_t>());
					if (unit) {
						interval = make_uniq<BoundConstantExpression>(Value(unit));
						if (index == 0)
							std::swap(args[0], args[1]);
						return "__ora_whole_ds";
					}
					interval = make_uniq<BoundConstantExpression>(std::move(value));
				}
			}
			return nullptr;
		}
		if ((left == Id::SQLNULL || right == Id::SQLNULL) && (name == "+" || name == "-")) {
			return name == "+" ? "__ora_interval_sum" : "__ora_interval_difference";
		}
		if ((right == Id::INTERVAL && name == "*" && left != Id::INTERVAL) ||
		    (name == "+" && left == Id::INTERVAL && is_datetime(right))) {
			std::swap(args[0], args[1]);
			std::swap(left, right);
		}
		if (is_datetime(left) && right == Id::INTERVAL && (name == "+" || name == "-")) {
			// A fixed duration on a native timestamp has identical semantics. Preserve DuckDB's
			// monotonicity proof and row-group pruning for that case.
			if (left == Id::TIMESTAMP && args[1]->IsFoldable()) {
				Value value;
				if (ExpressionExecutor::TryEvaluateScalar(context, *args[1], value) &&
				    (value.IsNull() || value.GetValue<interval_t>().months == 0)) {
					args[1] = make_uniq<BoundConstantExpression>(std::move(value));
					return nullptr;
				}
			}
			return name == "+" ? "__ora_add_interval" : "__ora_sub_interval";
		}
		if (left == Id::INTERVAL && right == Id::INTERVAL && (name == "+" || name == "-")) {
			return name == "+" ? "__ora_interval_sum" : "__ora_interval_difference";
		}
		if (left == Id::INTERVAL && (name == "*" || name == "/")) {
			NumericLiteral(args[1]);
			if (name == "*" && args[1]->GetReturnType().IsIntegral()) {
				return nullptr;
			}
			if (args[1]->GetReturnType().IsNumeric()) {
				return name == "*" ? "__ora_interval_mul" : "__ora_interval_div";
			}
		}
		return nullptr;
	}
	if (!is_datetime(left) && !is_datetime(right)) {
		return nullptr;
	}
	if (name == "-" && is_date(left) && is_date(right) && (left != Id::DATE || right != Id::DATE)) {
		return "__ora_date_difference";
	}
	if (name == "+" && is_datetime(right) && args[0]->GetReturnType().IsNumeric()) {
		std::swap(args[0], args[1]);
		std::swap(left, right);
	}
	if ((name == "+" || name == "-") && is_datetime(left) && args[1]->GetReturnType().IsNumeric()) {
		if (left == Id::DATE && (right == Id::INTEGER || right == Id::SMALLINT || right == Id::TINYINT)) {
			return nullptr;
		}
		return name == "+" ? "__ora_add_days" : "__ora_sub_days";
	}
	return nullptr;
}

} // namespace oracle_compat
} // namespace duckdb
