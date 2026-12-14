#pragma once

#include "duckdb/common/types/interval.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include <string_view>

namespace duckdb {
namespace oracle_compat {

enum class Field : uint8_t { YEAR, MONTH, DAY, HOUR, MINUTE, SECOND, NONE };

inline Field IntervalField(const string &unit) {
	static const char *names[] = {"year", "month", "day", "hour", "minute", "second"};
	for (uint8_t i = 0; i < 6; i++) {
		if (StringUtil::CIEquals(unit, names[i])) {
			return static_cast<Field>(i);
		}
	}
	return Field::NONE;
}

inline void CheckFields(Field first, Field last, int precision, int scale) {
	if (first > last || last == Field::NONE || (first <= Field::MONTH && last > Field::MONTH)) {
		throw InvalidInputException("Invalid interval field range");
	}
	if (precision < 0 || precision > 9 || scale < 0 || scale > 6) {
		throw InvalidInputException("Oracle interval precision must be 0 to 9 with 0 to 6 fractional digits");
	}
}

// Shared by SQL literals and the SQL-standard forms of TO_DSINTERVAL and TO_YMINTERVAL.
// Limit every field before multiplying. Keep days separate from the sub-day component.
class IntervalReader {
public:
	explicit IntervalReader(std::string_view input) : text(input) {
	}

	interval_t Read(Field first, Field last, int precision = 2, int scale = 6, bool allow_iso = false) {
		CheckFields(first, last, precision, scale);
		Spaces();
		const int sign = Take('-') ? -1 : 1;
		if (sign == 1) {
			Take('+');
		}
		if (allow_iso && Take('P')) {
			return Iso(sign, first == Field::YEAR);
		}
		Spaces();
		int64_t number[6] = {};
		for (auto i = static_cast<int>(first); i <= static_cast<int>(last); ++i) {
			auto field = static_cast<Field>(i);
			const bool leading = field == first;
			if (!leading) {
				if (field == Field::HOUR) {
					if (!Spaces())
						Fail();
				} else if (!Take(field == Field::MONTH ? '-' : ':')) {
					Fail();
				}
			}
			auto start = pos;
			while (Digit()) {
				if (pos - start >= 9)
					Fail();
				number[i] = number[i] * 10 + (text[pos++] - '0');
			}
			if (start == pos || (leading && pos - start > idx_t(precision) && number[i] != 0)) {
				throw InvalidInputException("Invalid Oracle interval or leading precision exceeded");
			}
			if (!leading && number[i] >= (field == Field::MONTH ? 12 : (field == Field::HOUR ? 24 : 60))) {
				throw InvalidInputException("Oracle interval trailing field out of range");
			}
		}
		int64_t fraction = 0;
		if (last == Field::SECOND && Take('.')) {
			if (!Digit())
				Fail();
			for (int i = 0; i < scale; i++) {
				fraction = fraction * 10 + (Digit() ? text[pos++] - '0' : 0);
			}
			if (Digit() && text[pos] >= '5')
				fraction++;
			while (Digit())
				++pos;
			for (int i = scale; i < 6; i++)
				fraction *= 10;
		}
		Spaces();
		if (pos != text.size())
			Fail();
		int64_t months = number[0] * 12 + number[1];
		int64_t micros = (number[3] * 3600 + number[4] * 60 + number[5]) * Interval::MICROS_PER_SEC + fraction;
		return {NumericCast<int32_t>(sign * months),
		        NumericCast<int32_t>(sign * (number[2] + micros / Interval::MICROS_PER_DAY)),
		        sign * (micros % Interval::MICROS_PER_DAY)};
	}

private:
	// ISO 8601 permits both families in one input. Each Oracle conversion selects its own fields.
	interval_t Iso(int sign, bool year_month) {
		int previous = -1;
		int64_t fields[6] = {};
		int64_t fraction = 0;
		bool time = false;
		while (pos < text.size()) {
			if (!time && Take('T'))
				time = true;
			if (!Digit())
				Fail();
			auto start = pos;
			int64_t number = 0;
			while (Digit()) {
				if (pos - start >= 9)
					Fail();
				number = number * 10 + text[pos++] - '0';
			}
			const bool decimal = Take('.');
			if (decimal) {
				if (!Digit())
					Fail();
				for (int i = 0; i < 6; i++)
					fraction = fraction * 10 + (Digit() ? text[pos++] - '0' : 0);
				if (Digit() && text[pos] >= '5')
					++fraction;
				while (Digit())
					++pos;
			}
			if (pos >= text.size())
				Fail();
			const auto marker = text[pos++];
			int field = -1;
			if (time) {
				if (marker == 'H')
					field = 3;
				if (marker == 'M')
					field = 4;
				if (marker == 'S')
					field = 5;
			} else {
				if (marker == 'Y')
					field = 0;
				if (marker == 'M')
					field = 1;
				if (marker == 'D')
					field = 2;
			}
			if (field <= previous || (decimal && field != 5))
				Fail();
			previous = field;
			fields[field] = number;
		}
		if (previous < 0)
			Fail();
		if (year_month)
			return {NumericCast<int32_t>(sign * (fields[0] * 12 + fields[1])), 0, 0};
		auto micros = (fields[3] * 3600 + fields[4] * 60 + fields[5]) * Interval::MICROS_PER_SEC + fraction;
		const auto days = fields[2] + micros / Interval::MICROS_PER_DAY;
		if (days > 999999999)
			Fail();
		return {0, NumericCast<int32_t>(sign * days), sign * (micros % Interval::MICROS_PER_DAY)};
	}
	bool Digit() const {
		return pos < text.size() && text[pos] >= '0' && text[pos] <= '9';
	}
	bool Take(char c) {
		if (pos >= text.size() || text[pos] != c)
			return false;
		++pos;
		return true;
	}
	bool Spaces() {
		auto begin = pos;
		while (pos < text.size() && StringUtil::CharacterIsSpace(text[pos]))
			++pos;
		return pos != begin;
	}
	[[noreturn]] static void Fail() {
		throw InvalidInputException("Invalid Oracle interval literal");
	}
	std::string_view text;
	idx_t pos = 0;
};
} // namespace oracle_compat
} // namespace duckdb
