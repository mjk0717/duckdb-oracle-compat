#include "duckdb/common/vector_operations/binary_executor.hpp"
#include "duckdb/common/vector_operations/unary_executor.hpp"
#include "duckdb/parser/oracle_interval.hpp"
#include "duckdb/function/built_in_functions.hpp"
#include "duckdb/function/scalar_function.hpp"

#include <cmath>

namespace duckdb {
namespace oracle_compat {
namespace {
constexpr int64_t DAY_MICROS = Interval::MICROS_PER_DAY;

interval_t Duration(int64_t days, int64_t micros) {
	days += micros / DAY_MICROS;
	micros %= DAY_MICROS;
	if (days > 0 && micros < 0) {
		--days;
		micros += DAY_MICROS;
	} else if (days < 0 && micros > 0) {
		++days;
		micros -= DAY_MICROS;
	}
	if (days > 999999999 || days < -999999999)
		throw OutOfRangeException("Interval exceeds nine day digits");
	return {0, NumericCast<int32_t>(days), micros};
}

interval_t YearMonth(double months) {
	if (!std::isfinite(months) || std::abs(months) > 2147483647) {
		throw OutOfRangeException("Year-month interval exceeds DuckDB month storage");
	}
	return {static_cast<int32_t>(std::round(months)), 0, 0};
}

interval_t DaySecond(double days, double micros) {
	if (!std::isfinite(days) || !std::isfinite(micros) || std::abs(days) > 1000000000 || std::abs(micros) > 9.22e18) {
		throw OutOfRangeException("Day-second interval out of range");
	}
	auto whole = static_cast<int64_t>(days);
	return Duration(whole, static_cast<int64_t>(std::round((days - double(whole)) * DAY_MICROS + micros)));
}

template <int SIGN>
void Combine(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<interval_t, interval_t, interval_t>(
	    args.data[0], args.data[1], result, [](interval_t a, interval_t b) {
		    if (a.months || b.months) {
			    if (a.days || a.micros || b.days || b.micros) {
				    throw InvalidInputException("Cannot mix YEAR TO MONTH and DAY TO SECOND intervals");
			    }
			    return YearMonth(double(a.months) + SIGN * double(b.months));
		    }
		    const auto days_a = int64_t(a.days) + a.micros / DAY_MICROS;
		    const auto days_b = int64_t(b.days) + b.micros / DAY_MICROS;
		    return Duration(days_a + SIGN * days_b, (a.micros % DAY_MICROS) + SIGN * (b.micros % DAY_MICROS));
	    });
}

template <bool DIVIDE>
void Scale(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<interval_t, double, interval_t>(
	    args.data[0], args.data[1], result, [](interval_t input, double factor) {
		    if (DIVIDE && factor == 0)
			    throw InvalidInputException("Cannot divide an interval by zero");
		    if (!std::isfinite(factor))
			    throw InvalidInputException("Non-finite interval factor");
		    if (input.months) {
			    if (input.days || input.micros)
				    throw InvalidInputException("Cannot scale mixed interval families");
			    return YearMonth(DIVIDE ? input.months / factor : input.months * factor);
		    }
		    const auto days = double(input.days) + double(input.micros / DAY_MICROS);
		    const auto micros = double(input.micros % DAY_MICROS);
		    return DIVIDE ? DaySecond(days / factor, micros / factor) : DaySecond(days * factor, micros * factor);
	    });
}

template <bool YM>
Field GetUnit(string_t value) {
	auto unit = value.GetString();
	StringUtil::Trim(unit);
	auto field = IntervalField(unit);
	if (field == Field::NONE || (field <= Field::MONTH) != YM) {
		throw InvalidInputException("Invalid unit for %s: %s", YM ? "NUMTOYMINTERVAL" : "NUMTODSINTERVAL", unit);
	}
	return field;
}

interval_t NumericInterval(double number, Field field) {
	switch (field) {
	case Field::YEAR:
		return YearMonth(number * 12);
	case Field::MONTH:
		return YearMonth(number);
	case Field::DAY:
		return DaySecond(number, 0);
	case Field::HOUR:
		return DaySecond(number / 24, 0);
	case Field::MINUTE:
		return DaySecond(number / 1440, 0);
	case Field::SECOND:
		return DaySecond(number / 86400, 0);
	default:
		throw InternalException("Unrecognized interval unit");
	}
}

template <int64_t PER_DAY>
interval_t WholeUnits(int64_t number) {
	const auto days = number / PER_DAY;
	if (days > 999999999 || days < -999999999)
		throw OutOfRangeException("Interval exceeds nine day digits");
	return {0, static_cast<int32_t>(days), (number % PER_DAY) * (DAY_MICROS / PER_DAY)};
}

interval_t NumericInterval(int64_t number, Field field) {
	switch (field) {
	case Field::DAY:
		return WholeUnits<1>(number);
	case Field::HOUR:
		return WholeUnits<24>(number);
	case Field::MINUTE:
		return WholeUnits<1440>(number);
	case Field::SECOND:
		return WholeUnits<86400>(number);
	default:
		throw InternalException("Unrecognized duration unit");
	}
}

template <bool YM, class T = double>
void NumberToInterval(DataChunk &args, ExpressionState &, Vector &result) {
	if (args.data[1].GetVectorType() == VectorType::CONSTANT_VECTOR && !ConstantVector::IsNull(args.data[1])) {
		auto field = GetUnit<YM>(args.data[1].Values<string_t>()[0].GetValue());
		UnaryExecutor::Execute<T, interval_t>(args.data[0], result, [&](T x) { return NumericInterval(x, field); });
		return;
	}
	BinaryExecutor::Execute<T, string_t, interval_t>(
	    args.data[0], args.data[1], result, [](T x, string_t unit) { return NumericInterval(x, GetUnit<YM>(unit)); });
}

template <bool YM>
void TextToInterval(DataChunk &args, ExpressionState &, Vector &result) {
	UnaryExecutor::Execute<string_t, interval_t>(args.data[0], result, [](string_t text) {
		IntervalReader reader(std::string_view(text.GetData(), text.GetSize()));
		return YM ? reader.Read(Field::YEAR, Field::MONTH, 9, 6, true)
		          : reader.Read(Field::DAY, Field::SECOND, 9, 6, true);
	});
}
} // namespace

void RegisterIntervals(BuiltinFunctions &loader) {
	auto reg = [&](const char *name, vector<LogicalType> types, scalar_function_t fn) {
		ScalarFunction scalar(Identifier(name), std::move(types), LogicalType::INTERVAL, std::move(fn));
		scalar.SetFallible();
		loader.AddFunction(std::move(scalar));
	};
	reg("__ora_interval_sum", {LogicalType::INTERVAL, LogicalType::INTERVAL}, Combine<1>);
	reg("__ora_interval_difference", {LogicalType::INTERVAL, LogicalType::INTERVAL}, Combine<-1>);
	reg("__ora_interval_mul", {LogicalType::INTERVAL, LogicalType::DOUBLE}, Scale<false>);
	reg("__ora_interval_div", {LogicalType::INTERVAL, LogicalType::DOUBLE}, Scale<true>);
	reg("numtoyminterval", {LogicalType::DOUBLE, LogicalType::VARCHAR}, NumberToInterval<true>);
	reg("numtodsinterval", {LogicalType::DOUBLE, LogicalType::VARCHAR}, NumberToInterval<false>);
	reg("__ora_whole_ds", {LogicalType::BIGINT, LogicalType::VARCHAR}, NumberToInterval<false, int64_t>);
	reg("to_yminterval", {LogicalType::VARCHAR}, TextToInterval<true>);
	reg("to_dsinterval", {LogicalType::VARCHAR}, TextToInterval<false>);
}
} // namespace oracle_compat
} // namespace duckdb
