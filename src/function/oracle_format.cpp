#include "oracle_format.hpp"
#include "duckdb/parser/oracle_format.hpp"
#include "duckdb/common/types/timestamp.hpp"

namespace duckdb {
namespace oracle_compat {
namespace {

enum class Part : uint8_t {
	LITERAL,
	PUNCT,
	Y,
	RR,
	RRRR,
	SIGNED_YEAR,
	GROUP_YEAR,
	ISO_YEAR,
	CENTURY,
	MONTH_NUM,
	MONTH_NAME,
	ROMAN,
	DAY_NUM,
	DOY,
	WEEKDAY,
	WEEKDAY_NUM,
	JULIAN,
	QUARTER,
	WEEK,
	ISO_WEEK,
	MONTH_WEEK,
	H24,
	H12,
	MINUTES,
	SECONDS,
	DAY_SECONDS,
	MERIDIAN,
	ERA,
	FRACTION
};

struct Element {
	Part part;
	string text;
	int width;
	bool fm;
	bool fx;
	bool ordinal;
	vector<string> names;
	int following_digits = 0;
};

struct Spec {
	const char *token;
	Part part;
	int width;
	const char *native;
};

// Longest token first within each prefix. Native specifiers are used only for matching semantics.
constexpr Spec SPECS[] = {{"HH24", Part::H24, 2, "%H"},
                          {"HH12", Part::H12, 2, "%I"},
                          {"HH", Part::H12, 2, "%I"},
                          {"SSSSS", Part::DAY_SECONDS, 5, nullptr},
                          {"SS", Part::SECONDS, 2, "%S"},
                          {"MI", Part::MINUTES, 2, "%M"},
                          {"A.M.", Part::MERIDIAN, 0, nullptr},
                          {"P.M.", Part::MERIDIAN, 0, nullptr},
                          {"AM", Part::MERIDIAN, 0, "%p"},
                          {"PM", Part::MERIDIAN, 0, "%p"},
                          {"A.D.", Part::ERA, 0, nullptr},
                          {"B.C.", Part::ERA, 0, nullptr},
                          {"AD", Part::ERA, 0, nullptr},
                          {"BC", Part::ERA, 0, nullptr},
                          {"SYYYY", Part::SIGNED_YEAR, 4, nullptr},
                          {"Y,YYY", Part::GROUP_YEAR, 4, nullptr},
                          {"YYYY", Part::Y, 4, "%Y"},
                          {"YYY", Part::Y, 3, nullptr},
                          {"YY", Part::Y, 2, "%y"},
                          {"Y", Part::Y, 1, nullptr},
                          {"RRRR", Part::RRRR, 4, "%Y"},
                          {"RR", Part::RR, 2, "%y"},
                          {"IYYY", Part::ISO_YEAR, 4, "%G"},
                          {"IYY", Part::ISO_YEAR, 3, nullptr},
                          {"IY", Part::ISO_YEAR, 2, nullptr},
                          {"IW", Part::ISO_WEEK, 2, "%V"},
                          {"I", Part::ISO_YEAR, 1, nullptr},
                          {"SCC", Part::CENTURY, 2, nullptr},
                          {"CC", Part::CENTURY, 2, nullptr},
                          {"MONTH", Part::MONTH_NAME, 9, "%B"},
                          {"MON", Part::MONTH_NAME, 3, "%b"},
                          {"MM", Part::MONTH_NUM, 2, "%m"},
                          {"RM", Part::ROMAN, 4, nullptr},
                          {"DDD", Part::DOY, 3, "%j"},
                          {"DD", Part::DAY_NUM, 2, "%d"},
                          {"DAY", Part::WEEKDAY, 9, "%A"},
                          {"DY", Part::WEEKDAY, 3, "%a"},
                          {"D", Part::WEEKDAY_NUM, 1, nullptr},
                          {"Q", Part::QUARTER, 1, nullptr},
                          {"WW", Part::WEEK, 2, nullptr},
                          {"W", Part::MONTH_WEEK, 1, nullptr},
                          {"J", Part::JULIAN, 7, nullptr},
                          {"FF", Part::FRACTION, 6, "%f"},
                          {"X", Part::PUNCT, 0, "."}};

bool IsKorean(const string &nls) {
	const auto lang = StringUtil::Upper(FormatParameter(nls, "NLS_DATE_LANGUAGE", "AMERICAN"));
	if (lang == "KOREAN") {
		return true;
	}
	if (lang != "AMERICAN" && lang != "ENGLISH") {
		throw InvalidInputException("Unsupported Oracle NLS_DATE_LANGUAGE '%s'", lang);
	}
	return false;
}

void AddName(Element &el, string name, bool output, idx_t padding = 0) {
	if (output) {
		if (StringUtil::CharacterToLower(el.text[0]) == el.text[0]) {
			name = StringUtil::Lower(name);
		} else if (StringUtil::CharacterToUpper(el.text[1]) == el.text[1]) {
			name = StringUtil::Upper(name);
		} else {
			name = StringUtil::Lower(name);
			name[0] = StringUtil::CharacterToUpper(name[0]);
		}
		if (!el.fm && padding > name.size()) {
			name.resize(padding, ' ');
		}
	}
	el.names.push_back(std::move(name));
}

void CompileNames(Element &el, bool korean, bool output) {
	if (el.part == Part::MERIDIAN) {
		const bool dotted = el.text.size() == 4;
		AddName(el, korean ? "오전" : (dotted ? "A.M." : "AM"), output);
		AddName(el, korean ? "오후" : (dotted ? "P.M." : "PM"), output);
	} else if (el.part == Part::ERA) {
		const bool dotted = el.text.size() == 4;
		AddName(el, korean ? "서기" : (dotted ? "A.D." : "AD"), output);
		AddName(el, korean ? "기원전" : (dotted ? "B.C." : "BC"), output);
	} else if (el.part == Part::ROMAN) {
		for (auto name : {"I", "II", "III", "IV", "V", "VI", "VII", "VIII", "IX", "X", "XI", "XII"}) {
			AddName(el, name, output, 4);
		}
	} else if (el.part == Part::MONTH_NAME) {
		auto names = el.width == 3 ? Date::MonthNamesAbbreviated() : Date::MonthNames();
		for (int i = 0; i < 12; i++) {
			if (korean) {
				string pad = output && !el.fm && i < 9 ? " " : "";
				el.names.push_back(pad + std::to_string(i + 1) + "월");
			} else {
				AddName(el, names[i].GetString(), output, el.width);
			}
		}
		if (!output && !korean && !el.fx) {
			auto alternate = el.width == 3 ? Date::MonthNames() : Date::MonthNamesAbbreviated();
			for (int i = 0; i < 12; i++) {
				el.names.push_back(alternate[i].GetString());
			}
		}
	} else if (el.part == Part::WEEKDAY) {
		auto names = el.width == 3 ? Date::DayNamesAbbreviated() : Date::DayNames();
		constexpr const char *days[] = {"일", "월", "화", "수", "목", "금", "토"};
		for (int i = 0; i < 7; i++) {
			if (korean) {
				el.names.push_back(string(days[i]) + (el.width == 3 ? "" : "요일"));
			} else {
				AddName(el, names[i].GetString(), output, el.width);
			}
		}
	}
}

enum class Mode { OUTPUT, INPUT, TIMESTAMP_INPUT };

// Length fully identifies each of the four common layouts, including their separators.
idx_t FixedDateLength(const string &upper) {
	if (upper == "YYYYMMDD") {
		return 8;
	}
	if (upper == "YYYY-MM-DD") {
		return 10;
	}
	if (upper == "YYYYMMDDHH24MISS") {
		return 14;
	}
	if (upper == "YYYY-MM-DD HH24:MI:SS") {
		return 19;
	}
	return 0;
}

struct DateModel {
	vector<Element> parts;
	string native_mask;
	bool native = true;
	bool needs_today = false;
	bool korean;
	idx_t output_size = 0;
	idx_t fixed_length = 0;

	DateModel(const string &mask, const string &nls, Mode mode) : korean(IsKorean(nls)) {
		const auto upper = StringUtil::Upper(mask);
		const bool output = mode == Mode::OUTPUT;
		fixed_length = FixedDateLength(upper);
		if (output && fixed_length) {
			return;
		}
		bool fm = false, fx = false;
		bool year = false, month = false, doy = false, julian = false;
		uint64_t seen = 0;
		auto mark = [&](Part field) {
			const auto bit = uint64_t(1) << static_cast<uint8_t>(field);
			if ((seen & bit) != 0) {
				throw InvalidInputException("Duplicate Oracle date format element in '%s'", mask);
			}
			seen |= bit;
		};
		for (idx_t pos = 0; pos < mask.size();) {
			const auto start = pos;
			if (mask[pos] == '"' || !StringUtil::CharacterIsAlphaNumeric(mask[pos])) {
				const auto quoted = mask[pos] == '"';
				string text;
				if (quoted) {
					auto end = mask.find('"', pos + 1);
					if (end == string::npos) {
						throw InvalidInputException("Unclosed quoted text in Oracle datetime format");
					}
					text = mask.substr(pos + 1, end - pos - 1);
					pos = end + 1;
				} else {
					while (pos < mask.size() && mask[pos] != '"' && !StringUtil::CharacterIsAlphaNumeric(mask[pos])) {
						pos++;
					}
					text = mask.substr(start, pos - start);
				}
				for (auto c : text) {
					if (c == '%') {
						native_mask += '%';
					}
					native_mask += c;
				}
				output_size += text.size();
				parts.push_back({quoted ? Part::LITERAL : Part::PUNCT, std::move(text), 0, fm, fx, false, {}});
				continue;
			}
			if (upper.compare(pos, 2, "FM") == 0 || upper.compare(pos, 2, "FX") == 0) {
				auto &modifier = upper[pos + 1] == 'M' ? fm : fx;
				modifier = !modifier;
				native = false;
				pos += 2;
				continue;
			}
			const Spec *spec = nullptr;
			for (auto &candidate : SPECS) {
				if (upper[pos] == candidate.token[0] &&
				    upper.compare(pos, strlen(candidate.token), candidate.token) == 0) {
					spec = &candidate;
					break;
				}
			}
			if (!spec) {
				throw InvalidInputException("Unsupported Oracle datetime format near '%s'", mask.substr(start));
			}
			pos += strlen(spec->token);
			auto field = spec->part;
			auto width = spec->width;
			auto directive = spec->native;
			if (field == Part::FRACTION && pos < mask.size() && StringUtil::CharacterIsDigit(mask[pos])) {
				width = mask[pos++] - '0';
				if (width == 0) {
					throw InvalidInputException("Expected FF1 through FF9 in Oracle datetime format");
				}
				directive = width == 3 ? "%g" : width == 6 ? "%f" : width == 9 ? "%n" : nullptr;
				if (!directive && mode == Mode::TIMESTAMP_INPUT) {
					directive = width <= 6 ? "%f" : "%n";
				}
			}
			auto text = field == Part::PUNCT ? "." : mask.substr(start, pos - start);
			bool ordinal = output && width && upper.compare(pos, 2, "TH") == 0;
			if (ordinal) {
				pos += 2;
			}
			if (mode == Mode::INPUT) {
				auto group = field;
				switch (field) {
				case Part::Y:
				case Part::SIGNED_YEAR:
				case Part::GROUP_YEAR:
				case Part::RR:
				case Part::RRRR:
					year = field != Part::RR && width == 4 && field != Part::RRRR;
					group = Part::Y;
					break;
				case Part::MONTH_NAME:
				case Part::MONTH_NUM:
				case Part::ROMAN:
					month = true;
					group = Part::MONTH_NUM;
					break;
				case Part::DOY:
					doy = true;
					break;
				case Part::JULIAN:
					julian = true;
					break;
				case Part::H24:
					group = Part::H12;
					break;
				case Part::WEEKDAY_NUM:
					group = Part::WEEKDAY;
					break;
				case Part::ISO_YEAR:
				case Part::ISO_WEEK:
				case Part::CENTURY:
				case Part::QUARTER:
				case Part::WEEK:
				case Part::MONTH_WEEK:
				case Part::FRACTION:
					throw InvalidInputException("Invalid Oracle TO_DATE format element '%s'", text);
				default:
					break;
				}
				if (field != Part::PUNCT) {
					mark(group);
				}
			}
			Element el {field, text, width, fm, fx, ordinal, {}};
			CompileNames(el, korean, output);
			if (!directive || ordinal || (!el.names.empty() && (output || korean))) {
				native = false;
			} else {
				native_mask += directive;
			}
			output_size += 14;
			parts.push_back(std::move(el));
		}
		if (parts.empty()) {
			throw InvalidInputException("Empty Oracle datetime format");
		}
		if (mode == Mode::INPUT) {
			auto has = [&](Part f) {
				return (seen & (uint64_t(1) << static_cast<uint8_t>(f))) != 0;
			};
			if ((julian && (has(Part::Y) || month || has(Part::DAY_NUM) || doy || has(Part::ERA))) ||
			    (doy && (month || has(Part::DAY_NUM))) ||
			    (has(Part::DAY_SECONDS) && (has(Part::H12) || has(Part::MINUTES) || has(Part::SECONDS)))) {
				throw InvalidInputException("Conflicting Oracle TO_DATE format elements in '%s'", mask);
			}
			int digits = 0;
			for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
				auto &part = *it;
				if (part.part == Part::H24 && has(Part::MERIDIAN)) {
					throw InvalidInputException("HH24 and AM/PM cannot be combined in Oracle TO_DATE");
				}
				// Distinguish 240229 from 20240229 when the year accepts either two or four digits.
				part.following_digits = digits;
				digits = part.width && part.names.empty() ? digits + part.width : 0;
			}
			needs_today = !julian && (!year || (!month && !doy));
		}
	}
};

template <Mode MODE>
struct CompiledDate : DateModel {
	CompiledDate(const string &mask, const string &nls) : DateModel(mask, nls, MODE) {
	}
};

using ParseData = FormatData<CompiledDate<Mode::INPUT>>;
using PrintData = FormatData<CompiledDate<Mode::OUTPUT>>;

[[noreturn]] void InvalidDate(string_t input) {
	throw InvalidInputException("Value '%s' does not match Oracle TO_DATE format", input.GetString());
}

bool IsTimePart(Part part) {
	return part >= Part::H24 && part <= Part::MERIDIAN;
}

int ExpandYear(int number, int current) {
	auto century = current / 100;
	century += int(current % 100 >= 50) - int(number >= 50);
	return century * 100 + number;
}

int ReadNumber(const char *&p, const char *end, int width, bool strict) {
	int number = 0;
	const auto start = p;
	while (p != end && p - start < width && StringUtil::CharacterIsDigit(*p)) {
		number = number * 10 + (*p++ - '0');
	}
	if (start == p || (strict && p - start != width)) {
		return -1;
	}
	return number;
}

void SkipSpaces(const char *&p, const char *end) {
	while (p != end && StringUtil::CharacterIsSpace(*p)) {
		p++;
	}
}

bool Matches(const char *p, const char *end, const string &text) {
	return idx_t(end - p) >= text.size() && StringUtil::CIEquals(p, text.size(), text.data(), text.size());
}

bool ParseDate(const DateModel &model, string_t input, int current_year, int current_month, timestamp_sec_t &result) {
	auto p = input.GetData();
	const auto end = p + input.GetSize();
	int year = current_year, month = current_month, day = 1, doy = -1, julian = -1, weekday = -1;
	int hour = 0, minute = 0, second = 0, meridian = -1;
	bool bc = false, twelve = false, full_width = true, require_width = false;
	for (const auto &el : model.parts) {
		auto field = el.part;
		if (!el.fx && field != Part::LITERAL) {
			SkipSpaces(p, end);
			if (p == end && IsTimePart(field)) {
				continue;
			}
		}
		if (field == Part::LITERAL || field == Part::PUNCT) {
			if (el.fx || field == Part::LITERAL) {
				if (!Matches(p, end, el.text)) {
					return false;
				}
				p += el.text.size();
			} else {
				for (char c : el.text) {
					if (StringUtil::CharacterIsSpace(c)) {
						continue;
					}
					if (p != end && !StringUtil::CharacterIsAlphaNumeric(*p)) {
						p++;
						SkipSpaces(p, end);
					} else {
						if (!full_width && p != end) {
							return false;
						}
						require_width = true;
					}
				}
			}
			continue;
		}
		if (field == Part::MONTH_NUM && !el.fx && !model.korean && p != end && StringUtil::CharacterIsAlpha(*p)) {
			// MM also accepts an English month name outside exact mode.
			int found = 0;
			for (auto names : {Date::MonthNames(), Date::MonthNamesAbbreviated()}) {
				for (int i = 0; i < 12; i++) {
					auto name = names[i];
					if (idx_t(end - p) >= name.GetSize() &&
					    StringUtil::CIEquals(p, name.GetSize(), name.GetData(), name.GetSize())) {
						found = i + 1;
						p += name.GetSize();
						break;
					}
				}
				if (found) {
					break;
				}
			}
			if (!found) {
				return false;
			}
			month = found;
			require_width = false;
			full_width = true;
			continue;
		}
		if (!el.names.empty()) {
			idx_t longest = 0;
			int index = -1;
			for (idx_t i = 0; i < el.names.size(); i++) {
				auto &name = el.names[i];
				if (name.size() > longest && Matches(p, end, name)) {
					longest = name.size();
					index = NumericCast<int>(i);
				}
			}
			if (index < 0) {
				return false;
			}
			p += longest;
			switch (field) {
			case Part::MERIDIAN:
				meridian = index;
				break;
			case Part::ERA:
				bc = index == 1;
				break;
			case Part::WEEKDAY:
				weekday = index + 1;
				break;
			default:
				month = index % 12 + 1;
				break;
			}
			require_width = false;
			full_width = true;
			continue;
		}
		if (field == Part::SIGNED_YEAR && p != end && (*p == '-' || *p == '+')) {
			bc = *p++ == '-';
		}
		if (field == Part::GROUP_YEAR) {
			year = ReadNumber(p, end, 1, true) * 1000;
			if (year < 0 || p == end || *p++ != ',') {
				return false;
			}
			auto remainder = ReadNumber(p, end, 3, true);
			if (remainder < 0) {
				return false;
			}
			year += remainder;
			continue;
		}
		const auto start = p;
		auto width = el.width;
		if (!el.fx && (field == Part::RR || field == Part::RRRR || (field == Part::Y && width == 2))) {
			auto next = p;
			while (next < end && next - p < el.following_digits + 4 && StringUtil::CharacterIsDigit(*next)) {
				next++;
			}
			width = next - p >= el.following_digits + 4 ? 4 : 2;
		}
		const auto number = ReadNumber(p, end, width, (el.fx && !el.fm) || require_width);
		if (number < 0) {
			return false;
		}
		full_width = p - start == width;
		require_width = false;
		switch (field) {
		case Part::Y:
			year =
			    width == 4 ? number : current_year - (current_year % int(NumericHelper::POWERS_OF_TEN[width])) + number;
			break;
		case Part::SIGNED_YEAR:
			year = number;
			break;
		case Part::RR:
		case Part::RRRR:
			year = p - start <= 2 ? ExpandYear(number, current_year) : number;
			break;
		case Part::MONTH_NUM:
			month = number;
			break;
		case Part::DAY_NUM:
			day = number;
			break;
		case Part::WEEKDAY_NUM:
			weekday = number;
			break;
		case Part::DOY:
			doy = number;
			break;
		case Part::JULIAN:
			julian = number;
			break;
		case Part::H12:
			twelve = true;
			hour = number;
			break;
		case Part::H24:
			hour = number;
			break;
		case Part::MINUTES:
			minute = number;
			break;
		case Part::SECONDS:
			second = number;
			break;
		case Part::DAY_SECONDS:
			hour = number / 3600;
			minute = number / 60 % 60;
			second = number % 60;
			break;
		default:
			return false;
		}
	}
	if (!model.parts.back().fx) {
		SkipSpaces(p, end);
	}
	if (p != end || hour > 23 || minute > 59 || second > 59 || (twelve && (hour == 0 || hour > 12))) {
		return false;
	}
	if (meridian >= 0) {
		hour = hour % 12 + meridian * 12;
	}
	date_t date;
	if (julian >= 0) {
		if (julian < 1 || julian > 5373484) {
			return false;
		}
		date = date_t(julian - 2440588);
	} else {
		if (year == 0 || year > 9999 || (bc && year > 4712)) {
			return false;
		}
		if (bc) {
			year = 1 - year;
		}
		if (doy >= 0) {
			if (doy < 1 || doy > 365 + int(Date::IsLeapYear(year))) {
				return false;
			}
			date = date_t(Date::FromDate(year, 1, 1).days + doy - 1);
		} else if (!Date::TryFromDate(year, month, day, date)) {
			return false;
		}
	}
	if (weekday >= 0 && weekday != Date::ExtractISODayOfTheWeek(date) % 7 + 1) {
		return false;
	}
	result = timestamp_sec_t(int64_t(date.days) * Interval::SECS_PER_DAY + hour * 3600 + minute * 60 + second);
	return true;
}

// A pair containing a non-digit must not become a valid number after subtraction.
int ReadPair(const char *p) {
	if (!StringUtil::CharacterIsDigit(p[0]) || !StringUtil::CharacterIsDigit(p[1])) {
		return -1;
	}
	return (p[0] - '0') * 10 + p[1] - '0';
}

bool TryFixedDate(string_t input, idx_t length, timestamp_sec_t &result) {
	if (input.GetSize() != length) {
		return false;
	}
	const auto p = input.GetData();
	const bool compact = length == 8 || length == 14;
	if (!compact && (p[4] != '-' || p[7] != '-')) {
		return false;
	}
	auto century = ReadPair(p);
	auto year = ReadPair(p + 2);
	auto month = ReadPair(p + (compact ? 4 : 5));
	auto day = ReadPair(p + (compact ? 6 : 8));
	date_t date;
	if (century < 0 || year < 0 || (century == 0 && year == 0) || month <= 0 || day <= 0 ||
	    !Date::TryFromDate(century * 100 + year, month, day, date)) {
		return false;
	}
	int64_t seconds = int64_t(date.days) * Interval::SECS_PER_DAY;
	if (length > 10) {
		if (!compact && (p[10] != ' ' || p[13] != ':' || p[16] != ':')) {
			return false;
		}
		auto hour = ReadPair(p + (compact ? 8 : 11));
		auto minute = ReadPair(p + (compact ? 10 : 14));
		auto second = ReadPair(p + (compact ? 12 : 17));
		if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) {
			return false;
		}
		seconds += hour * 3600 + minute * 60 + second;
	}
	result = timestamp_sec_t(seconds);
	return true;
}

template <bool TRY_PARSE>
void ReadDate(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &model = ParseData::Get(state);
	int32_t year = 0, month = 0, day;
	if (model.needs_today) {
		if (args.ColumnCount() != 4 || args.data[3].GetVectorType() != VectorType::CONSTANT_VECTOR ||
		    ConstantVector::IsNull(args.data[3])) {
			throw InvalidInputException("A constant reference timestamp is required for a partial Oracle date");
		}
		Date::Convert(Timestamp::GetDate(args.data[3].Values<timestamp_t>()[0].GetValue()), year, month, day);
	}
	using R = typename std::conditional<TRY_PARSE, optional<timestamp_sec_t>, timestamp_sec_t>::type;
	UnaryExecutor::Execute<string_t, timestamp_sec_t>(args.data[0], result, [&](string_t input) -> R {
		timestamp_sec_t parsed;
		if ((model.fixed_length && TryFixedDate(input, model.fixed_length, parsed)) ||
		    ParseDate(model, input, year, month, parsed)) {
			return parsed;
		}
		if constexpr (TRY_PARSE) {
			return nullopt;
		} else {
			InvalidDate(input);
		}
	});
}

void AppendNumber(string &out, int value, int width) {
	char buf[16];
	auto end = buf + sizeof(buf);
	auto p = NumericHelper::FormatUnsigned(value, end);
	while (end - p < width) {
		*--p = '0';
	}
	out.append(p, end);
}

void AppendOrdinal(string &out, int value, const string &token) {
	auto digit = value / 10 % 10 == 1 ? 0 : value % 10;
	const auto suffix = digit == 1 ? "ST" : digit == 2 ? "ND" : digit == 3 ? "RD" : "TH";
	if (token[0] == StringUtil::CharacterToLower(token[0])) {
		out += StringUtil::CharacterToLower(suffix[0]);
		out += StringUtil::CharacterToLower(suffix[1]);
	} else {
		out += suffix;
	}
}

template <class T>
date_t SplitFormatDate(T input, int64_t &time) {
	if (!input.IsFinite()) {
		throw InvalidInputException("Cannot format an infinite Oracle datetime");
	}
	int64_t days;
	Timestamp::SplitTime(input.value, Interval::SECS_PER_DAY * T::PRECISION, days, time);
	return date_t(NumericCast<int32_t>(days));
}

// Fill the result string in place. There is no per-row format dispatch or intermediate string.
template <class T>
void PrintFixedDate(Vector &values, Vector &result, idx_t length) {
	auto &heap = StringVector::GetStringHeap(result);
	const auto compact = length == 8 || length == 14;
	UnaryExecutor::Execute<T, string_t>(values, result, [&](T input) {
		int64_t time;
		const auto date = SplitFormatDate(input, time);
		int32_t year, month, day;
		Date::Convert(date, year, month, day);
		if (year < -4711 || year > 9999) {
			throw OutOfRangeException("Oracle DATE outside the supported calendar range");
		}
		year = year <= 0 ? 1 - year : year;
		auto str = heap.EmptyString(length);
		auto ptr = str.GetDataWriteable();
		if (compact) {
			TimeToStringCast::FormatTwoDigits(ptr, year / 100);
			TimeToStringCast::FormatTwoDigits(ptr + 2, year % 100);
			TimeToStringCast::FormatTwoDigits(ptr + 4, month);
			TimeToStringCast::FormatTwoDigits(ptr + 6, day);
		} else {
			DateToStringCast::Format(ptr, year, month, day, 4, false);
		}
		if (length > 10) {
			auto seconds = int32_t(time / T::PRECISION);
			if (compact) {
				TimeToStringCast::FormatTwoDigits(ptr + 8, seconds / 3600);
				TimeToStringCast::FormatTwoDigits(ptr + 10, seconds / 60 % 60);
				TimeToStringCast::FormatTwoDigits(ptr + 12, seconds % 60);
			} else {
				ptr[10] = ' ';
				TimeToStringCast::Format(ptr + 11, 8, seconds / 3600, seconds / 60 % 60, seconds % 60, 0, nullptr);
			}
		}
		str.Finalize();
		return str;
	});
}

const string &WeekdayName(const Element &el, date_t date) {
	return el.names[Date::ExtractISODayOfTheWeek(date) % Interval::DAYS_PER_WEEK];
}

template <class T>
void PrintDate(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &model = PrintData::Get(state);
	if (model.fixed_length) {
		PrintFixedDate<T>(args.data[0], result, model.fixed_length);
		return;
	}
	auto &heap = StringVector::GetStringHeap(result);
	// A standalone DAY or DY already has all seven names with the requested language, case and padding.
	if (model.parts.size() == 1 && model.parts.front().part == Part::WEEKDAY) {
		const auto &weekday = model.parts.front();
		UnaryExecutor::Execute<T, string_t>(args.data[0], result, [&](T input) {
			int64_t time;
			const auto date = SplitFormatDate(input, time);
			return heap.AddString(WeekdayName(weekday, date));
		});
		return;
	}
	string out;
	out.reserve(model.output_size);
	UnaryExecutor::Execute<T, string_t>(args.data[0], result, [&](T input) {
		if (!input.IsFinite()) {
			throw InvalidInputException("Cannot format an infinite Oracle datetime");
		}
		int64_t epoch, fraction, days, seconds;
		Timestamp::SplitTime(input.value, T::PRECISION, epoch, fraction);
		Timestamp::SplitTime(epoch, Interval::SECS_PER_DAY, days, seconds);
		date_t date(NumericCast<int32_t>(days));
		int32_t year, month, day;
		Date::Convert(date, year, month, day);
		const auto hour = int(seconds / 3600);
		const auto abs_year = year <= 0 ? 1 - year : year;
		out.clear();
		for (const auto &el : model.parts) {
			int value;
			int width = el.fm ? 0 : el.width;
			switch (el.part) {
			case Part::LITERAL:
			case Part::PUNCT:
				out += el.text;
				continue;
			case Part::Y:
				value = abs_year % int(NumericHelper::POWERS_OF_TEN[el.width]);
				break;
			case Part::RRRR:
				value = abs_year;
				break;
			case Part::RR:
				value = abs_year % 100;
				break;
			case Part::SIGNED_YEAR:
				if (year <= 0 || !el.fm) {
					out += year <= 0 ? '-' : ' ';
				}
				value = abs_year;
				break;
			case Part::GROUP_YEAR:
				AppendNumber(out, abs_year / 1000, 1);
				out += ',';
				AppendNumber(out, abs_year % 1000, 3);
				continue;
			case Part::CENTURY:
				if (el.text.size() == 3 && (year <= 0 || !el.fm)) {
					out += year <= 0 ? '-' : ' ';
				}
				value = (abs_year - 1) / 100 + 1;
				break;
			case Part::ISO_YEAR: {
				auto iso = Date::ExtractISOYearNumber(date);
				value = (iso <= 0 ? 1 - iso : iso) % int(NumericHelper::POWERS_OF_TEN[el.width]);
				break;
			}
			case Part::MONTH_NUM:
				value = month;
				break;
			case Part::MONTH_NAME:
			case Part::ROMAN:
				out += el.names[month - 1];
				continue;
			case Part::DAY_NUM:
				value = day;
				break;
			case Part::DOY:
				value = Date::ExtractDayOfTheYear(date);
				break;
			case Part::WEEKDAY:
				out += WeekdayName(el, date);
				continue;
			case Part::WEEKDAY_NUM:
				value = Date::ExtractISODayOfTheWeek(date) % 7 + 1;
				break;
			case Part::JULIAN:
				value = NumericCast<int>(Date::ExtractJulianDay(date));
				width = 0;
				break;
			case Part::QUARTER:
				value = (month - 1) / 3 + 1;
				break;
			case Part::WEEK:
				value = (Date::ExtractDayOfTheYear(date) - 1) / 7 + 1;
				break;
			case Part::MONTH_WEEK:
				value = (day - 1) / 7 + 1;
				break;
			case Part::ISO_WEEK:
				value = Date::ExtractISOWeekNumber(date);
				break;
			case Part::H24:
				value = hour;
				break;
			case Part::H12:
				value = (hour + 11) % 12 + 1;
				break;
			case Part::MINUTES:
				value = int(seconds / 60 % 60);
				break;
			case Part::SECONDS:
				value = int(seconds % 60);
				break;
			case Part::DAY_SECONDS:
				value = int(seconds);
				break;
			case Part::MERIDIAN:
				out += el.names[hour >= 12];
				continue;
			case Part::ERA:
				out += el.names[year <= 0];
				continue;
			case Part::FRACTION: {
				auto nanos = fraction * (1000000000 / T::PRECISION);
				value = int(nanos / NumericHelper::POWERS_OF_TEN[9 - el.width]);
				width = el.width;
				break;
			}
			default:
				throw InternalException("Invalid Oracle format element");
			}
			if (value < 0) {
				throw OutOfRangeException("Date predates Julian day zero");
			}
			AppendNumber(out, value, width);
			if (el.ordinal) {
				AppendOrdinal(out, value, el.text);
			}
		}
		return heap.AddString(out);
	});
}

bool NumberMask(const string &mask) {
	if (!mask.empty() && (mask.back() == 'X' || mask.back() == 'x')) {
		return true;
	}
	bool quoted = false;
	for (idx_t pos = 0; pos < mask.size(); pos++) {
		if (mask[pos] == '"') {
			quoted = !quoted;
		} else if (!quoted && (mask[pos] == '0' || mask[pos] == '9')) {
			// FF9 is the only datetime token containing a 9.
			if (mask[pos] != '9' || pos < 2 || StringUtil::CharacterToUpper(mask[pos - 1]) != 'F' ||
			    StringUtil::CharacterToUpper(mask[pos - 2]) != 'F') {
				return true;
			}
		}
	}
	return false;
}
} // namespace

FormatPlan PlanFormat(const string &name, const string &mask, const string &nls) {
	if (name == "to_char" && NumberMask(mask)) {
		return {"__ora_format_number", mask, false, false};
	}
	auto mode = name == "to_date" ? Mode::INPUT : name == "to_char" ? Mode::OUTPUT : Mode::TIMESTAMP_INPUT;
	DateModel plan(mask, nls, mode);
	if (mode == Mode::INPUT) {
		return {plan.needs_today ? "__ora_parse_date_now" : "__ora_parse_date", mask, false, plan.needs_today};
	}
	if (plan.native && (mode == Mode::TIMESTAMP_INPUT || !plan.fixed_length)) {
		return {mode == Mode::OUTPUT ? "strftime" : "strptime", std::move(plan.native_mask), true, false};
	}
	if (mode == Mode::TIMESTAMP_INPUT) {
		throw InvalidInputException("Unsupported Oracle TO_TIMESTAMP format '%s'", mask);
	}
	return {"__ora_format_date", mask, false, false};
}

void RegisterFormats(BuiltinFunctions &loader) {
	auto reg = [&](const char *name, LogicalType input, LogicalType output, scalar_function_t fn,
	               bind_scalar_function_t bind, bool today) {
		vector<LogicalType> types {std::move(input), LogicalType::VARCHAR, LogicalType::VARCHAR};
		if (today) {
			types.push_back(LogicalType::TIMESTAMP);
		}
		ScalarFunction scalar(Identifier(name), std::move(types), std::move(output), std::move(fn), bind);
		scalar.SetFallible();
		loader.AddFunction(std::move(scalar));
	};
	reg("__ora_parse_date", LogicalType::VARCHAR, LogicalType::TIMESTAMP_S, ReadDate<false>, ParseData::Bind, false);
	reg("__ora_parse_date_now", LogicalType::VARCHAR, LogicalType::TIMESTAMP_S, ReadDate<false>, ParseData::Bind, true);
	reg("__ora_nullable_date", LogicalType::VARCHAR, LogicalType::TIMESTAMP_S, ReadDate<true>, ParseData::Bind, false);
	reg("__ora_nullable_date_now", LogicalType::VARCHAR, LogicalType::TIMESTAMP_S, ReadDate<true>, ParseData::Bind,
	    true);
	reg("__ora_format_date", LogicalType::TIMESTAMP, LogicalType::VARCHAR, PrintDate<timestamp_t>, PrintData::Bind,
	    false);
	reg("__ora_format_ns", LogicalType::TIMESTAMP_NS, LogicalType::VARCHAR, PrintDate<timestamp_ns_t>, PrintData::Bind,
	    false);
	RegisterNumberFormat(loader);
}

} // namespace oracle_compat
} // namespace duckdb
