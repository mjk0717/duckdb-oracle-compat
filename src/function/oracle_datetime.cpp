#include "duckdb/common/operator/cast_operators.hpp"
#include "duckdb/common/types/date.hpp"
#include "duckdb/common/types/interval.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/common/vector_operations/binary_executor.hpp"
#include "duckdb/common/vector_operations/unary_executor.hpp"
#include "duckdb/function/function_set.hpp"
#include "duckdb/function/built_in_functions.hpp"

#include <cmath>
#include <type_traits>

namespace duckdb {
namespace oracle_compat {
namespace {

constexpr int64_t DAY = Interval::SECS_PER_DAY;
constexpr int64_t SECOND = Interval::MICROS_PER_SEC;

int64_t FloorDiv(int64_t value, int64_t divisor) {
	return value / divisor - (value % divisor < 0);
}

int64_t Seconds(date_t value) {
	return int64_t(value.days) * DAY;
}

int64_t Seconds(timestamp_sec_t value) {
	return value.value;
}

int64_t Seconds(timestamp_t value) {
	return FloorDiv(value.value, SECOND);
}

int64_t Seconds(timestamp_ns_t value) {
	// The nanosecond infinity sentinel would otherwise look like a finite date in 2262.
	if (!value.IsFinite()) {
		throw OutOfRangeException("Infinite Oracle DATE");
	}
	return FloorDiv(value.value, timestamp_ns_t::PRECISION);
}

int64_t Seconds(timestamp_tz_t value) {
	return FloorDiv(value.value, SECOND);
}

// Proleptic Gregorian bounds in seconds, 4712 BC through AD 9999.
constexpr int64_t ORACLE_DATE_START = -210831897600LL;
constexpr int64_t ORACLE_DATE_END = 253402300800LL;

bool ValidDate(int64_t seconds) {
	return seconds >= ORACLE_DATE_START && seconds < ORACLE_DATE_END;
}

timestamp_sec_t CheckedDate(int64_t seconds) {
	if (!ValidDate(seconds)) {
		throw OutOfRangeException("Oracle DATE outside the supported calendar range");
	}
	return timestamp_sec_t(seconds);
}

date_t DayOf(int64_t seconds) {
	return date_t(NumericCast<int32_t>(FloorDiv(seconds, DAY)));
}

template <class T, bool TRY>
void ToDate(DataChunk &args, ExpressionState &, Vector &result) {
	UnaryExecutor::Execute<T, timestamp_sec_t>(args.data[0], result, [](T input) {
		const auto seconds = FloorDiv(input.value, T::PRECISION);
		if constexpr (TRY) {
			if (!input.IsFinite() || !ValidDate(seconds))
				return optional<timestamp_sec_t>();
			return optional<timestamp_sec_t>(timestamp_sec_t(seconds));
		} else {
			if (!input.IsFinite())
				throw OutOfRangeException("Infinite Oracle DATE");
			return CheckedDate(seconds);
		}
	});
}

int64_t DayOffset(double days) {
	if (!std::isfinite(days) || std::abs(days) > 5400000) {
		throw OutOfRangeException("Invalid Oracle date offset");
	}
	return static_cast<int64_t>(std::round(days * DAY));
}

template <class T, int SIGN>
void ShiftDays(DataChunk &args, ExpressionState &, Vector &result) {
	if (args.data[1].GetVectorType() == VectorType::CONSTANT_VECTOR && !ConstantVector::IsNull(args.data[1])) {
		const auto delta = SIGN * DayOffset(args.data[1].Values<double>()[0].GetValue());
		UnaryExecutor::Execute<T, timestamp_sec_t>(
		    args.data[0], result, [&](T input) { return CheckedDate(CheckedDate(Seconds(input)).value + delta); });
		return;
	}
	BinaryExecutor::Execute<T, double, timestamp_sec_t>(args.data[0], args.data[1], result, [](T input, double days) {
		return CheckedDate(CheckedDate(Seconds(input)).value + SIGN * DayOffset(days));
	});
}

template <class L, class R>
void DateDifference(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<L, R, double>(args.data[0], args.data[1], result, [](L left, R right) {
		return double(CheckedDate(Seconds(left)).value - CheckedDate(Seconds(right)).value) / DAY;
	});
}

// ADD_MONTHS carries a month end forward. INTERVAL arithmetic requires the exact day to exist.
date_t MoveMonth(date_t date, int64_t count, bool adjust) {
	int32_t year, month, day;
	Date::Convert(date, year, month, day);
	if (count < -180000 || count > 180000) {
		throw OutOfRangeException("Month offset outside the Oracle calendar range");
	}
	const auto index = int64_t(year) * 12 + month - 1 + count;
	const auto new_year = NumericCast<int32_t>(FloorDiv(index, 12));
	const auto new_month = NumericCast<int32_t>(index - int64_t(new_year) * 12 + 1);
	if (adjust && day >= 28) {
		const auto last = Date::MonthDays(new_year, new_month);
		if (day == Date::MonthDays(year, month) || day > last) {
			day = last;
		}
	}
	date_t result;
	if (!Date::TryFromDate(new_year, new_month, day, result)) {
		throw InvalidInputException("Invalid day for target month in Oracle INTERVAL arithmetic");
	}
	return result;
}

void AddDateMonths(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<date_t, int64_t, timestamp_sec_t>(
	    args.data[0], args.data[1], result, [](date_t date, int64_t count) {
		    CheckedDate(Seconds(date));
		    return CheckedDate(Seconds(MoveMonth(date, count, true)));
	    });
}

void AddMonths(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<timestamp_t, int64_t, timestamp_sec_t>(
	    args.data[0], args.data[1], result, [](timestamp_t input, int64_t count) {
		    auto seconds = CheckedDate(Seconds(input)).value;
		    const auto date = DayOf(seconds);
		    return CheckedDate(Seconds(MoveMonth(date, count, true)) + seconds - Seconds(date));
	    });
}

void LastDay(DataChunk &args, ExpressionState &, Vector &result) {
	UnaryExecutor::Execute<timestamp_t, timestamp_sec_t>(args.data[0], result, [](timestamp_t input) {
		auto seconds = CheckedDate(Seconds(input)).value;
		int32_t y, m, d;
		Date::Convert(DayOf(seconds), y, m, d);
		return CheckedDate(seconds + (Date::MonthDays(y, m) - d) * DAY);
	});
}

void MonthsBetween(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<timestamp_t, timestamp_t, double>(
	    args.data[0], args.data[1], result, [](timestamp_t left, timestamp_t right) {
		    const auto a = CheckedDate(Seconds(left)).value;
		    const auto b = CheckedDate(Seconds(right)).value;
		    const auto date_a = DayOf(a), date_b = DayOf(b);
		    int32_t y1, m1, d1, y2, m2, d2;
		    Date::Convert(date_a, y1, m1, d1);
		    Date::Convert(date_b, y2, m2, d2);
		    const double months = 12 * (y1 - y2) + m1 - m2;
		    if (d1 == d2 || (d1 == Date::MonthDays(y1, m1) && d2 == Date::MonthDays(y2, m2))) {
			    return months;
		    }
		    const auto time_diff = (a - Seconds(date_a)) - (b - Seconds(date_b));
		    return months + double((d1 - d2) * DAY + time_diff) / (31 * DAY);
	    });
}

template <class T, class R, int SIGN>
void ShiftInterval(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<T, interval_t, R>(args.data[0], args.data[1], result, [](T input, interval_t amount) {
		const auto seconds = CheckedDate(Seconds(input)).value;
		if (amount.months != 0) {
			if (amount.days || amount.micros) {
				throw InvalidInputException("Cannot mix YEAR TO MONTH and DAY TO SECOND intervals");
			}
			auto date = DayOf(seconds);
			auto next = MoveMonth(date, SIGN * int64_t(amount.months), false);
			auto shift = Seconds(next) - Seconds(date);
			CheckedDate(seconds + shift);
			if constexpr (R::PRECISION == 1) {
				return R(seconds + shift);
			} else {
				return R(input.value + shift * SECOND);
			}
		}
		// Deal with whole days and sub-day portions separately to avoid overflowing microseconds.
		const int64_t delta = int64_t(amount.days) * DAY + amount.micros / SECOND;
		const auto shifted = CheckedDate(seconds + SIGN * delta);
		if constexpr (R::PRECISION == 1) {
			return shifted;
		} else {
			const auto micros =
			    shifted.value * SECOND + (input.value - seconds * SECOND) + SIGN * (amount.micros % SECOND);
			CheckedDate(FloorDiv(micros, SECOND));
			return R(micros);
		}
	});
}

enum class Unit : uint8_t {
	CENTURY,
	YEAR,
	ISO_YEAR,
	QUARTER,
	MONTH,
	WEEK,
	ISO_WEEK,
	YEAR_WEEK,
	MONTH_WEEK,
	DAY_UNIT,
	HOUR,
	MINUTE
};

Unit CalendarUnit(string_t value) {
	auto f = StringUtil::Upper(value.GetString());
	if (f == "DD" || f == "DDD" || f == "J")
		return Unit::DAY_UNIT;
	if (f == "MI")
		return Unit::MINUTE;
	if (f == "HH" || f == "HH12" || f == "HH24")
		return Unit::HOUR;
	if (f == "MM" || f == "MON" || f == "MONTH" || f == "RM")
		return Unit::MONTH;
	if (f == "Q")
		return Unit::QUARTER;
	if (f == "IW")
		return Unit::ISO_WEEK;
	if (f == "WW")
		return Unit::YEAR_WEEK;
	if (f == "W")
		return Unit::MONTH_WEEK;
	if (f == "D" || f == "DAY" || f == "DY")
		return Unit::WEEK;
	if (f == "YYYY" || f == "YYY" || f == "YY" || f == "Y" || f == "SYYYY" || f == "YEAR" || f == "SYEAR")
		return Unit::YEAR;
	if (f == "IYYY" || f == "IYY" || f == "IY" || f == "I")
		return Unit::ISO_YEAR;
	if (f == "CC" || f == "SCC")
		return Unit::CENTURY;
	throw InvalidInputException("Unsupported Oracle calendar format '%s'", f);
}

template <class T>
timestamp_sec_t CalendarBoundary(T value, Unit unit, bool round) {
	const auto seconds = CheckedDate(Seconds(value)).value;
	if (unit == Unit::DAY_UNIT || unit == Unit::HOUR || unit == Unit::MINUTE) {
		const auto size = unit == Unit::DAY_UNIT ? DAY : (unit == Unit::HOUR ? 3600 : 60);
		return CheckedDate(FloorDiv(seconds + (round ? size / 2 : 0), size) * size);
	}
	const auto date = DayOf(seconds);
	if (unit == Unit::WEEK || unit == Unit::ISO_WEEK || unit == Unit::YEAR_WEEK || unit == Unit::MONTH_WEEK) {
		int64_t offset;
		if (unit == Unit::YEAR_WEEK) {
			offset = (Date::ExtractDayOfTheYear(date) - 1) % 7;
		} else if (unit == Unit::MONTH_WEEK) {
			offset = (Date::ExtractDay(date) - 1) % 7;
		} else {
			offset = (Date::ExtractISODayOfTheWeek(date) - (unit == Unit::ISO_WEEK ? 1 : 0)) % 7;
		}
		auto start = Seconds(date) - offset * DAY;
		return CheckedDate(start + (round && seconds - start >= 7 * DAY / 2 ? 7 * DAY : 0));
	}
	int32_t y, m, d;
	Date::Convert(date, y, m, d);
	if (unit == Unit::ISO_YEAR) {
		const auto year = Date::ExtractISOYearNumber(date);
		auto base = Date::GetMondayOfCurrentWeek(Date::FromDate(year, 1, 4));
		if (round && seconds >= Seconds(Date::FromDate(year, 7, 1))) {
			base = Date::GetMondayOfCurrentWeek(Date::FromDate(year + 1, 1, 4));
		}
		return CheckedDate(Seconds(base));
	}
	if (unit == Unit::CENTURY) {
		auto start = NumericCast<int32_t>(FloorDiv(y - 1, 100) * 100 + 1);
		y = start + (round && y >= start + 50 ? 100 : 0);
		m = 1;
	} else if (unit == Unit::YEAR) {
		y += round && m >= 7 ? 1 : 0;
		m = 1;
	} else if (unit == Unit::QUARTER) {
		const auto q = (m - 1) / 3 * 3 + 1;
		m = q + (round && (m > q + 1 || (m == q + 1 && d >= 16)) ? 3 : 0);
	} else if (round && d >= 16) {
		m++;
	}
	if (m > 12) {
		y++;
		m -= 12;
	}
	return CheckedDate(Seconds(Date::FromDate(y, m, 1)));
}

template <bool ROUND, class T = timestamp_t>
void Calendar(DataChunk &args, ExpressionState &, Vector &result) {
	if (args.ColumnCount() == 1 ||
	    (args.data[1].GetVectorType() == VectorType::CONSTANT_VECTOR && !ConstantVector::IsNull(args.data[1]))) {
		auto unit =
		    args.ColumnCount() == 1 ? Unit::DAY_UNIT : CalendarUnit(args.data[1].Values<string_t>()[0].GetValue());
		UnaryExecutor::Execute<T, timestamp_sec_t>(args.data[0], result,
		                                           [&](T value) { return CalendarBoundary(value, unit, ROUND); });
		return;
	}
	BinaryExecutor::Execute<T, string_t, timestamp_sec_t>(
	    args.data[0], args.data[1], result,
	    [](T value, string_t fmt) { return CalendarBoundary(value, CalendarUnit(fmt), ROUND); });
}

int32_t Weekday(string_t value) {
	auto name = StringUtil::Upper(value.GetString());
	StringUtil::Trim(name);
	static const char *names[] = {"MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"};
	for (int32_t i = 0; i < 7; ++i) {
		if (StringUtil::StartsWith(name, names[i])) {
			return i + 1;
		}
	}
	throw InvalidInputException("Invalid English weekday for NEXT_DAY: %s", name);
}

timestamp_sec_t AfterWeekday(timestamp_t input, int32_t day) {
	const auto seconds = CheckedDate(Seconds(input)).value;
	int32_t offset = day - Date::ExtractISODayOfTheWeek(DayOf(seconds));
	return CheckedDate(seconds + (offset <= 0 ? offset + 7 : offset) * DAY);
}

void NextDay(DataChunk &args, ExpressionState &, Vector &result) {
	if (args.data[1].GetVectorType() == VectorType::CONSTANT_VECTOR && !ConstantVector::IsNull(args.data[1])) {
		const auto day = Weekday(args.data[1].Values<string_t>()[0].GetValue());
		UnaryExecutor::Execute<timestamp_t, timestamp_sec_t>(
		    args.data[0], result, [&](timestamp_t input) { return AfterWeekday(input, day); });
		return;
	}
	BinaryExecutor::Execute<timestamp_t, string_t, timestamp_sec_t>(
	    args.data[0], args.data[1], result,
	    [](timestamp_t input, string_t day) { return AfterWeekday(input, Weekday(day)); });
}

void CheckTimestampRange(date_t date) {
	constexpr auto max_days = NumericLimits<int64_t>::Maximum() / Interval::MICROS_PER_DAY;
	if ((date.days < -max_days || date.days > max_days) && date.IsFinite()) {
		throw ConversionException(CastExceptionText<date_t, timestamp_t>(date));
	}
}

// Native DATE casts can fail even on rows skipped by the binary executor due to a NULL on the other side.
void CheckMaskedDateCasts(const Vector &left, const Vector &right) {
	const auto lhs = left.Values<date_t>();
	const auto rhs = right.Values<date_t>();
	if (!lhs.CanHaveNull() && !rhs.CanHaveNull()) {
		return;
	}
	for (idx_t i = 0; i < lhs.size(); i++) {
		const auto a = lhs[i];
		const auto b = rhs[i];
		if (a.IsValid() != b.IsValid()) {
			CheckTimestampRange(a.IsValid() ? a.GetValue() : b.GetValue());
		}
	}
}

date_t CheckedMonthDate(date_t date) {
	if (date.days < ORACLE_DATE_START / DAY || date.days >= ORACLE_DATE_END / DAY) {
		CheckTimestampRange(date);
		throw OutOfRangeException("Oracle DATE outside the supported calendar range");
	}
	return date;
}

date_t CheckedMonthDate(timestamp_t input) {
	return DayOf(CheckedDate(Seconds(input)).value);
}

template <class T>
int32_t MonthIndex(T input) {
	int32_t year, month, day;
	Date::Convert(CheckedMonthDate(input), year, month, day);
	return year * Interval::MONTHS_PER_YEAR + month;
}

interval_t CheckedMonthInterval(int32_t months, int64_t limit) {
	if (std::abs(months) / Interval::MONTHS_PER_YEAR >= limit) {
		throw OutOfRangeException("Interval year precision exceeded");
	}
	return {months, 0, 0};
}

template <class T>
void YearMonthDifference(const Vector &left, const Vector &right, Vector &result, int64_t limit) {
	const bool left_constant = left.GetVectorType() == VectorType::CONSTANT_VECTOR;
	const bool right_constant = right.GetVectorType() == VectorType::CONSTANT_VECTOR;
	if (left_constant != right_constant) {
		const auto &values = left_constant ? right : left;
		const auto &base = left_constant ? left : right;
		if constexpr (std::is_same<T, date_t>::value) {
			if (base.size() && !ConstantVector::IsNull(base)) {
				CheckTimestampRange(base.Values<date_t>()[0].GetValue());
			}
		}
		// Defer Oracle calendar validation and month extraction until the first non-NULL pair.
		optional<int32_t> base_month;
		BinaryExecutor::Execute<T, T, interval_t>(values, base, result, [&](T value, T origin) {
			if (!base_month) {
				base_month = MonthIndex(origin);
			}
			const auto months = MonthIndex(value) - *base_month;
			return CheckedMonthInterval(left_constant ? -months : months, limit);
		});
		return;
	}
	if constexpr (std::is_same<T, date_t>::value) {
		if (!left_constant) {
			CheckMaskedDateCasts(left, right);
		}
	}
	BinaryExecutor::Execute<T, T, interval_t>(left, right, result, [&](T a, T b) {
		const auto left_month = MonthIndex(a);
		return CheckedMonthInterval(left_month - MonthIndex(b), limit);
	});
}

// A qualified datetime difference is an interval, even for two Oracle DATE operands.
template <bool YM, class T>
void QualifiedDifference(DataChunk &args, ExpressionState &, Vector &result) {
	static constexpr int64_t powers[] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000};
	if (args.data[2].GetVectorType() != VectorType::CONSTANT_VECTOR ||
	    args.data[3].GetVectorType() != VectorType::CONSTANT_VECTOR || ConstantVector::IsNull(args.data[2]) ||
	    ConstantVector::IsNull(args.data[3])) {
		throw InvalidInputException("Constant interval precision required");
	}
	const auto leading = args.data[2].Values<int32_t>()[0].GetValue();
	const auto scale = args.data[3].Values<int32_t>()[0].GetValue();
	if (leading < 0 || leading > 9 || scale < 0 || scale > 6)
		throw InvalidInputException("Invalid interval precision");
	const auto limit = powers[leading];
	if constexpr (YM) {
		YearMonthDifference<T>(args.data[0], args.data[1], result, limit);
	} else {
		const auto quantum = powers[6 - scale];
		BinaryExecutor::Execute<T, T, interval_t>(args.data[0], args.data[1], result, [&](T a, T b) -> interval_t {
			CheckedDate(Seconds(a));
			CheckedDate(Seconds(b));
			const auto delta = a.value - b.value;
			const auto rounded = ((delta + (delta < 0 ? -quantum / 2 : quantum / 2)) / quantum) * quantum;
			const auto days = rounded / Interval::MICROS_PER_DAY;
			if (std::abs(days) >= limit) {
				throw OutOfRangeException("Interval day precision exceeded");
			}
			return {0, NumericCast<int32_t>(days), rounded % Interval::MICROS_PER_DAY};
		});
	}
}

void Add(ScalarFunctionSet &set, vector<LogicalType> types, LogicalType output, scalar_function_t fn) {
	set.AddFunction(ScalarFunction({}, std::move(types), std::move(output), std::move(fn)));
}

void Register(BuiltinFunctions &loader, ScalarFunctionSet functions) {
	functions.SetFallible();
	loader.AddFunction(std::move(functions));
}

template <int SIGN>
void RegisterShift(BuiltinFunctions &loader) {
	ScalarFunctionSet days(Identifier(SIGN == 1 ? "__ora_add_days" : "__ora_sub_days"));
	Add(days, {LogicalType::DATE, LogicalType::DOUBLE}, LogicalType::TIMESTAMP_S, ShiftDays<date_t, SIGN>);
	Add(days, {LogicalType::TIMESTAMP_S, LogicalType::DOUBLE}, LogicalType::TIMESTAMP_S,
	    ShiftDays<timestamp_sec_t, SIGN>);
	Add(days, {LogicalType::TIMESTAMP, LogicalType::DOUBLE}, LogicalType::TIMESTAMP_S, ShiftDays<timestamp_t, SIGN>);
	Register(loader, std::move(days));

	ScalarFunctionSet intervals(Identifier(SIGN == 1 ? "__ora_add_interval" : "__ora_sub_interval"));
	Add(intervals, {LogicalType::DATE, LogicalType::INTERVAL}, LogicalType::TIMESTAMP_S,
	    ShiftInterval<date_t, timestamp_sec_t, SIGN>);
	Add(intervals, {LogicalType::TIMESTAMP_S, LogicalType::INTERVAL}, LogicalType::TIMESTAMP_S,
	    ShiftInterval<timestamp_sec_t, timestamp_sec_t, SIGN>);
	Add(intervals, {LogicalType::TIMESTAMP, LogicalType::INTERVAL}, LogicalType::TIMESTAMP,
	    ShiftInterval<timestamp_t, timestamp_t, SIGN>);
	Add(intervals, {LogicalType::TIMESTAMP_TZ, LogicalType::INTERVAL}, LogicalType::TIMESTAMP_TZ,
	    ShiftInterval<timestamp_tz_t, timestamp_tz_t, SIGN>);
	Register(loader, std::move(intervals));
}
} // namespace

void RegisterDateTime(BuiltinFunctions &loader) {
	RegisterShift<1>(loader);
	RegisterShift<-1>(loader);

	ScalarFunctionSet diff("__ora_date_difference");
	Add(diff, {LogicalType::TIMESTAMP_S, LogicalType::TIMESTAMP_S}, LogicalType::DOUBLE,
	    DateDifference<timestamp_sec_t, timestamp_sec_t>);
	Add(diff, {LogicalType::TIMESTAMP_S, LogicalType::DATE}, LogicalType::DOUBLE,
	    DateDifference<timestamp_sec_t, date_t>);
	Add(diff, {LogicalType::DATE, LogicalType::TIMESTAMP_S}, LogicalType::DOUBLE,
	    DateDifference<date_t, timestamp_sec_t>);
	Register(loader, std::move(diff));

	ScalarFunctionSet ns_trunc(Identifier("__ora_trunc_ns"));
	Add(ns_trunc, {LogicalType::TIMESTAMP_NS}, LogicalType::TIMESTAMP_S, Calendar<false, timestamp_ns_t>);
	Add(ns_trunc, {LogicalType::TIMESTAMP_NS, LogicalType::VARCHAR}, LogicalType::TIMESTAMP_S,
	    Calendar<false, timestamp_ns_t>);
	Register(loader, std::move(ns_trunc));
	for (bool round : {false, true}) {
		ScalarFunctionSet funcs(Identifier(round ? "__ora_round" : "__ora_trunc"));
		auto fn = round ? Calendar<true> : Calendar<false>;
		Add(funcs, {LogicalType::TIMESTAMP}, LogicalType::TIMESTAMP_S, fn);
		Add(funcs, {LogicalType::TIMESTAMP, LogicalType::VARCHAR}, LogicalType::TIMESTAMP_S, fn);
		Register(loader, std::move(funcs));
	}
	auto reg = [&](const char *name, vector<LogicalType> types, LogicalType out, scalar_function_t fn) {
		ScalarFunction scalar(Identifier(name), std::move(types), std::move(out), std::move(fn));
		scalar.SetFallible();
		loader.AddFunction(std::move(scalar));
	};
	reg("__ora_date", {LogicalType::TIMESTAMP}, LogicalType::TIMESTAMP_S, ToDate<timestamp_t, false>);
	reg("__ora_date_ns", {LogicalType::TIMESTAMP_NS}, LogicalType::TIMESTAMP_S, ToDate<timestamp_ns_t, false>);
	auto try_date = [&](const char *name, LogicalType input, scalar_function_t fn) {
		ScalarFunction scalar(Identifier(name), vector<LogicalType> {std::move(input)}, LogicalType::TIMESTAMP_S,
		                      std::move(fn));
		scalar.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
		loader.AddFunction(std::move(scalar));
	};
	try_date("__ora_try_date", LogicalType::TIMESTAMP, ToDate<timestamp_t, true>);
	try_date("__ora_try_date_ns", LogicalType::TIMESTAMP_NS, ToDate<timestamp_ns_t, true>);
	const vector<LogicalType> diff_types = {LogicalType::TIMESTAMP, LogicalType::TIMESTAMP, LogicalType::INTEGER,
	                                        LogicalType::INTEGER};
	reg("__ora_between_ym", diff_types, LogicalType::INTERVAL, QualifiedDifference<true, timestamp_t>);
	reg("__ora_between_dates_ym", {LogicalType::DATE, LogicalType::DATE, LogicalType::INTEGER, LogicalType::INTEGER},
	    LogicalType::INTERVAL, QualifiedDifference<true, date_t>);
	reg("__ora_between_ds", diff_types, LogicalType::INTERVAL, QualifiedDifference<false, timestamp_t>);
	reg("__ora_between_instants",
	    {LogicalType::TIMESTAMP_TZ, LogicalType::TIMESTAMP_TZ, LogicalType::INTEGER, LogicalType::INTEGER},
	    LogicalType::INTERVAL, QualifiedDifference<false, timestamp_tz_t>);
	reg("add_months", {LogicalType::TIMESTAMP, LogicalType::BIGINT}, LogicalType::TIMESTAMP_S, AddMonths);
	reg("__ora_add_date_months", {LogicalType::DATE, LogicalType::BIGINT}, LogicalType::TIMESTAMP_S, AddDateMonths);
	reg("__ora_last_day", {LogicalType::TIMESTAMP}, LogicalType::TIMESTAMP_S, LastDay);
	reg("months_between", {LogicalType::TIMESTAMP, LogicalType::TIMESTAMP}, LogicalType::DOUBLE, MonthsBetween);
	reg("next_day", {LogicalType::TIMESTAMP, LogicalType::VARCHAR}, LogicalType::TIMESTAMP_S, NextDay);
}
} // namespace oracle_compat
} // namespace duckdb
