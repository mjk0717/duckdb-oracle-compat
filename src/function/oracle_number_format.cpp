#include "oracle_format.hpp"
#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/planner/expression/bound_cast_expression.hpp"

#include <charconv>
#include <cmath>

namespace duckdb {
namespace oracle_compat {
namespace {

enum class Sign { LEADING, PLUS, TRAILING, MINUS, BRACKETS };

struct NumberModel {
	Sign sign = Sign::LEADING;
	bool fill = false;
	bool hex = false;
	bool lower = false;
	bool scientific = false;
	bool blank_zero = false;
	bool currency = false;
	int integers = 0;
	int scale = 0;
	int required = 0;
	int fraction_required = 0;
	string whole;
	char point = 0;
	char group = ',';
	idx_t width;

	NumberModel(const string &mask, const string &nls) {
		const auto chars = FormatParameter(nls, "NLS_NUMERIC_CHARACTERS", ".,");
		if (chars.size() != 2 || chars[0] == chars[1] || chars.find_first_of("0123456789+-<>") != string::npos ||
		    static_cast<unsigned char>(chars[0]) >= 128 || static_cast<unsigned char>(chars[1]) >= 128) {
			throw InvalidInputException("Invalid Oracle NLS_NUMERIC_CHARACTERS");
		}
		auto text = StringUtil::Upper(mask);
		auto error = [&]() {
			throw InvalidInputException("Invalid Oracle number format '%s'", mask);
		};
		if (StringUtil::StartsWith(text, "FM")) {
			fill = true;
			text.erase(0, 2);
		}
		if (StringUtil::EndsWith(text, "X")) {
			hex = true;
			lower = mask.back() == 'x';
			required = text.front() == '0';
			if (text.size() > 62 || text.find_first_not_of("X", required) != string::npos) {
				error();
			}
			integers = NumericCast<int>(text.size());
			width = text.size() + 1;
			return;
		}
		if (StringUtil::EndsWith(text, "EEEE")) {
			scientific = true;
			lower = mask.back() == 'e';
			text.resize(text.size() - 4);
		}
		if (StringUtil::StartsWith(text, "S")) {
			sign = Sign::PLUS;
			text.erase(0, 1);
		} else if (StringUtil::EndsWith(text, "MI") || StringUtil::EndsWith(text, "PR")) {
			sign = text.back() == 'I' ? Sign::MINUS : Sign::BRACKETS;
			text.resize(text.size() - 2);
		} else if (StringUtil::EndsWith(text, "S")) {
			sign = Sign::TRAILING;
			text.pop_back();
		}
		for (auto c : text) {
			switch (c) {
			case '$':
			case 'L':
				if (currency || point) {
					error();
				}
				currency = true;
				break;
			case 'B':
				if (blank_zero || point) {
					error();
				}
				blank_zero = true;
				break;
			case '9':
			case '0':
				if (point) {
					scale++;
					if (c == '0') {
						fraction_required = scale;
					}
				} else {
					if (c == '0' && required == 0) {
						required = integers + 1;
					}
					integers++;
					whole += c;
				}
				break;
			case ',':
			case 'G':
				if (point || whole.empty() || whole.back() == ',') {
					error();
				}
				whole += ',';
				group = c == 'G' ? chars[1] : ',';
				break;
			case '.':
			case 'D':
				if (point || (!whole.empty() && whole.back() == ',')) {
					error();
				}
				point = c == 'D' ? chars[0] : '.';
				break;
			default:
				error();
			}
		}
		if (integers + scale == 0 || integers + scale > 62 || (!whole.empty() && whole.back() == ',') ||
		    (text.find_first_of("DG") != string::npos && text.find_first_of(".,") != string::npos)) {
			error();
		}
		if (scientific && (integers != 1 || currency || blank_zero || sign != Sign::LEADING)) {
			error();
		}
		width =
		    (scientific ? 4 : 0) + whole.size() + (point != 0) + scale + currency + (sign == Sign::BRACKETS ? 2 : 1);
		if (required) {
			required = integers - required + 1;
		}
	}
};

// Digits are kept in base 10 up to rounding. In particular a DECIMAL(38,s) never passes through DOUBLE.
struct Digits {
	char buf[64];
	char *first;
	int size;
	int point;
	bool negative;

	template <class T>
	void Read(T value, int scale) {
		auto end = buf + sizeof(buf);
		if constexpr (std::is_same<T, hugeint_t>::value) {
			first = NumericHelper::FormatSigned(value, end);
			negative = *first == '-';
			first += negative;
		} else if constexpr (std::is_same<T, uhugeint_t>::value) {
			first = NumericHelper::FormatUnsigned(value, end);
			negative = false;
		} else {
			negative = value < 0;
			auto magnitude = static_cast<uint64_t>(value);
			first = NumericHelper::FormatUnsigned(negative ? uint64_t(0) - magnitude : magnitude, end);
		}
		size = int(end - first);
		point = size - scale;
	}

	template <class T>
	void ReadFloat(T value) {
		negative = value < 0;
		first = buf + 1;
		// Scientific form without a precision selects the shortest round-tripping digits.
		auto result = std::to_chars(first, buf + sizeof(buf), std::abs(value), std::chars_format::scientific);
		if (result.ec != std::errc()) {
			throw InvalidInputException("Cannot format Oracle floating-point value");
		}
		auto src = first;
		size = 0;
		while (src < result.ptr && *src != 'e') {
			if (*src != '.') {
				first[size++] = *src;
			}
			src++;
		}
		if (src + 1 >= result.ptr) {
			throw InvalidInputException("Invalid floating-point exponent");
		}
		auto minus = src[1] == '-';
		int exponent = 0;
		for (src += 2; src < result.ptr; src++) {
			exponent = exponent * 10 + (*src - '0');
		}
		point = 1 + (minus ? -exponent : exponent);
	}

	void Round(int scale) {
		auto keep = point + scale;
		if (keep >= 0 && keep < size && first[keep] >= '5') {
			int i = keep;
			while (i > 0 && first[i - 1] == '9') {
				i--;
			}
			if (i == 0) {
				first[0] = '1';
				size = 1;
				point++;
			} else {
				first[i - 1]++;
				size = i;
			}
		} else {
			size = MinValue(keep, size);
		}
		if (size <= 0 || first[0] == '0') {
			size = 0;
			point = 0;
			negative = false;
		}
	}

	char At(int index) const {
		return index >= 0 && index < size ? first[index] : '0';
	}
};

using NumberData = FormatData<NumberModel>;

string_t RenderSpecial(const NumberModel &m, Digits &d, StringHeap &heap, string &out) {
	out.clear();
	if (m.hex) {
		d.Round(0);
		if (d.negative || d.point > 18) {
			out.assign(m.width, '#');
			return heap.AddString(out);
		}
		uint64_t n = 0;
		for (int i = 0; i < d.point; i++) {
			n = n * 10 + (d.At(i) - '0');
		}
		char buffer[16];
		auto end = std::to_chars(buffer, buffer + sizeof(buffer), n, 16).ptr;
		const auto size = static_cast<idx_t>(end - buffer);
		if (size >= m.width) {
			out.assign(m.width, '#');
		} else {
			if (!m.fill || m.required) {
				out.append(m.width - size - (m.fill ? 1 : 0), m.required ? '0' : ' ');
				if (m.required && !m.fill) {
					out[0] = ' ';
				}
			}
			for (auto p = buffer; p < end; p++) {
				out += m.lower ? *p : StringUtil::CharacterToUpper(*p);
			}
		}
	} else {
		d.Round(1 + m.scale - d.point);
		int exponent = d.size ? d.point - 1 : 0;
		if (!m.fill || d.negative) {
			out += d.negative ? '-' : ' ';
		}
		out += d.At(0);
		if (m.point) {
			out += m.point;
		}
		int places = m.scale;
		while (m.fill && places > m.fraction_required && d.At(places) == '0') {
			places--;
		}
		for (int i = 1; i <= places; i++) {
			out += d.At(i);
		}
		out += m.lower ? 'e' : 'E';
		out += exponent < 0 ? '-' : '+';
		if (std::abs(exponent) < 10) {
			out += '0';
		}
		out += to_string(std::abs(exponent));
	}
	return heap.AddString(out);
}

string_t RenderNumber(const NumberModel &m, Digits &d, StringHeap &heap, string &out) {
	d.Round(m.scale);
	out.clear();
	if (d.point > m.integers) {
		out.assign(m.width, '#');
		return heap.AddString(out);
	}
	if (m.blank_zero && d.point <= 0) {
		out.assign(m.fill ? 0 : m.width, ' ');
		return heap.AddString(out);
	}
	auto visible = MaxValue(m.required, d.size == 0 && m.integers > 0 ? 1 : d.point);
	auto skip = m.integers - MaxValue(0, visible);
	idx_t start = 0;
	while (start < m.whole.size() && (skip > 0 || m.whole[start] == ',')) {
		skip -= m.whole[start++] != ',';
	}
	if (!m.fill) {
		out.append(start, ' ');
	}
	if (m.sign == Sign::PLUS) {
		out += d.negative ? '-' : '+';
	} else if (m.sign == Sign::LEADING || m.sign == Sign::BRACKETS) {
		if (d.negative) {
			out += m.sign == Sign::BRACKETS ? '<' : '-';
		} else if (!m.fill) {
			out += ' ';
		}
	}
	if (m.currency) {
		out += '$';
	}
	auto digit = d.point - visible;
	for (idx_t i = start; i < m.whole.size(); i++) {
		out += m.whole[i] == ',' ? m.group : d.At(digit++);
	}
	if (m.point) {
		out += m.point;
		int places = m.scale;
		if (m.fill) {
			while (places > m.fraction_required && d.At(d.point + places - 1) == '0') {
				places--;
			}
		}
		for (int i = 0; i < places; i++) {
			out += d.At(d.point + i);
		}
	}
	if (m.sign == Sign::TRAILING) {
		out += d.negative ? '-' : '+';
	} else if (m.sign == Sign::MINUS || m.sign == Sign::BRACKETS) {
		if (d.negative) {
			out += m.sign == Sign::BRACKETS ? '>' : '-';
		} else if (!m.fill) {
			out += ' ';
		}
	}
	return heap.AddString(out);
}

template <class T>
void PrintNumber(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &model = NumberData::Get(state);
	auto &heap = StringVector::GetStringHeap(result);
	auto &type = args.data[0].GetType();
	const auto scale = type.id() == LogicalTypeId::DECIMAL ? DecimalType::GetScale(type) : 0;
	string out;
	out.reserve(model.width);
	UnaryExecutor::Execute<T, string_t>(args.data[0], result, [&](T value) {
		Digits digits;
		if constexpr (std::is_floating_point<T>::value) {
			if (!std::isfinite(value)) {
				out.assign(model.width, '#');
				return heap.AddString(out);
			}
			digits.ReadFloat(value);
		} else {
			digits.Read(value, scale);
		}
		return model.hex || model.scientific ? RenderSpecial(model, digits, heap, out)
		                                     : RenderNumber(model, digits, heap, out);
	});
}

unique_ptr<FunctionData> BindNumber(BindScalarFunctionInput &input) {
	auto &fn = input.GetBoundFunction();
	const auto &type = input.GetArguments()[0]->GetReturnType();
	if (type.id() == LogicalTypeId::UNKNOWN) {
		throw ParameterNotResolvedException();
	}
	if (!type.IsNumeric() && type.id() != LogicalTypeId::SQLNULL) {
		throw BinderException("Oracle TO_CHAR number format requires a numeric value");
	}
	fn.GetArguments()[0] = type;
	switch (type.InternalType()) {
	case PhysicalType::INT8:
		fn.SetFunctionCallback(PrintNumber<int8_t>);
		break;
	case PhysicalType::INT16:
		fn.SetFunctionCallback(PrintNumber<int16_t>);
		break;
	case PhysicalType::INT32:
		fn.SetFunctionCallback(PrintNumber<int32_t>);
		break;
	case PhysicalType::INT64:
		fn.SetFunctionCallback(PrintNumber<int64_t>);
		break;
	case PhysicalType::INT128:
		fn.SetFunctionCallback(PrintNumber<hugeint_t>);
		break;
	case PhysicalType::UINT8:
		fn.SetFunctionCallback(PrintNumber<uint8_t>);
		break;
	case PhysicalType::UINT16:
		fn.SetFunctionCallback(PrintNumber<uint16_t>);
		break;
	case PhysicalType::UINT32:
		fn.SetFunctionCallback(PrintNumber<uint32_t>);
		break;
	case PhysicalType::UINT64:
		fn.SetFunctionCallback(PrintNumber<uint64_t>);
		break;
	case PhysicalType::UINT128:
		fn.SetFunctionCallback(PrintNumber<uhugeint_t>);
		break;
	case PhysicalType::FLOAT:
		fn.SetFunctionCallback(PrintNumber<float>);
		break;
	case PhysicalType::DOUBLE:
		fn.SetFunctionCallback(PrintNumber<double>);
		break;
	default:
		throw BinderException("Unsupported Oracle TO_CHAR number type %s", type.ToString());
	}
	return NumberData::Bind(input);
}

// Render a scaled decimal once in a bounded buffer. An explicit VARCHAR cast keeps its stored scale.
template <class T>
void PlainDecimalText(DataChunk &args, ExpressionState &, Vector &result) {
	const auto &type = args.data[0].GetType();
	const auto width = DecimalType::GetWidth(type);
	const auto scale = DecimalType::GetScale(type);
	auto &heap = StringVector::GetStringHeap(result);
	UnaryExecutor::Execute<T, string_t>(args.data[0], result, [&](T value) {
		if (value == 0) {
			return string_t("0");
		}
		char buffer[Decimal::MAX_WIDTH_INT128 + 3];
		auto length = DecimalToString::DecimalLength(value, width, scale);
		DecimalToString::FormatDecimal(value, width, scale, buffer, length);
		auto begin = buffer;
		auto end = buffer + length;
		while (end[-1] == '0') {
			end--;
		}
		if (end[-1] == '.') {
			end--;
		}
		// The default number representation omits the zero before the radix point.
		if (buffer[0] == '0' && buffer[1] == '.') {
			begin++;
		} else if (buffer[0] == '-' && buffer[1] == '0' && buffer[2] == '.') {
			*++begin = '-';
		}
		return heap.AddString(begin, end - begin);
	});
}

unique_ptr<Expression> BindPlainText(FunctionBindExpressionInput &input) {
	auto &child = input.children[0];
	auto &type = child->GetReturnType();
	if (type.id() != LogicalTypeId::DECIMAL || DecimalType::GetScale(type) == 0 ||
	    DecimalType::GetWidth(type) > Decimal::MAX_WIDTH_INT128) {
		return BoundCastExpression::AddCastToType(input.context, std::move(child), LogicalType::VARCHAR);
	}
	auto &fn = input.bound_function;
	switch (type.InternalType()) {
	case PhysicalType::INT16:
		fn.SetFunctionCallback(PlainDecimalText<int16_t>);
		break;
	case PhysicalType::INT32:
		fn.SetFunctionCallback(PlainDecimalText<int32_t>);
		break;
	case PhysicalType::INT64:
		fn.SetFunctionCallback(PlainDecimalText<int64_t>);
		break;
	case PhysicalType::INT128:
		fn.SetFunctionCallback(PlainDecimalText<hugeint_t>);
		break;
	default:
		throw BinderException("Unsupported Oracle decimal type %s", type.ToString());
	}
	return nullptr;
}

// Pass numeric values through. String columns use the project's bare NUMBER type.
void ResolvePlainNumber(ResolveScalarFunctionTypesInput &input) {
	auto &fn = input.GetBoundFunction();
	auto type = input.GetArguments()[0]->GetReturnType();
	if (!type.IsNumeric()) {
		type = LogicalType::DECIMAL(18, 3);
	}
	fn.GetArguments()[0] = type;
	fn.SetReturnType(type);
}

void PlainNumber(DataChunk &args, ExpressionState &, Vector &result) {
	result.Reference(args.data[0]);
}

// Parse the mask once. Accumulate at most 18 digits directly in the decimal's
// physical representation without allocating a normalized string per row.
bool ParseNumber(const NumberModel &m, string_t input, int64_t &value) {
	const char *p = input.GetData();
	auto end = p + input.GetSize();
	while (p < end && StringUtil::CharacterIsSpace(*p)) {
		p++;
	}
	while (p < end && StringUtil::CharacterIsSpace(end[-1])) {
		end--;
	}
	if (p == end) {
		return false;
	}
	value = 0;
	if (m.hex) {
		if (end - p > m.integers) {
			return false;
		}
		auto parsed = std::from_chars(p, end, value, 16);
		return parsed.ec == std::errc() && parsed.ptr == end && value >= 0;
	}
	bool negative = false;
	if (m.sign == Sign::BRACKETS && *p == '<' && end[-1] == '>') {
		negative = true;
		p++;
		end--;
	} else if (m.sign == Sign::TRAILING || m.sign == Sign::MINUS) {
		if (end[-1] == '-' || end[-1] == '+') {
			negative = *--end == '-';
		}
	} else if (*p == '-' || *p == '+') {
		negative = *p++ == '-';
	}
	if (p < end && m.currency && *p == '$') {
		p++;
	}
	int whole = 0, fraction = 0;
	bool point = false;
	auto group_index = string::npos;
	for (; p < end; p++) {
		if (StringUtil::CharacterIsDigit(*p)) {
			if (point ? ++fraction > m.scale : ++whole > m.integers) {
				return false;
			}
			value = value * 10 + (*p - '0');
		} else if (!point && m.point && *p == m.point) {
			point = true;
		} else if (!point && *p == m.group && whole && p + 1 < end && StringUtil::CharacterIsDigit(p[1])) {
			auto remaining = static_cast<idx_t>(end - p - 1);
			if (group_index == string::npos) {
				const auto decimal = m.point ? static_cast<const char *>(memchr(p + 1, m.point, remaining)) : nullptr;
				remaining = decimal ? static_cast<idx_t>(decimal - p - 1) : remaining;
				if (remaining >= m.whole.size()) {
					return false;
				}
				group_index = m.whole.size() - remaining - 1;
			}
			if (group_index >= m.whole.size() || m.whole[group_index] != ',') {
				return false;
			}
		} else {
			return false;
		}
		if (group_index != string::npos) {
			group_index++;
		}
	}
	if (!whole && !fraction) {
		return false;
	}
	for (; fraction < m.scale; fraction++) {
		value *= 10;
	}
	if (negative) {
		value = -value;
	}
	return true;
}

unique_ptr<FunctionData> BindParseNumber(BindScalarFunctionInput &input) {
	auto data = make_uniq<NumberData>(input);
	const auto &m = data->model;
	if (m.scientific || m.integers + m.scale > 18 || (m.hex && m.integers > 14)) {
		throw BinderException("TO_NUMBER supports up to 18 decimal or 14 hexadecimal digits");
	}
	input.GetBoundFunction().SetReturnType(LogicalType::DECIMAL(18, NumericCast<uint8_t>(m.scale)));
	return std::move(data);
}

template <bool TRY_PARSE>
void ParseNumbers(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &model = NumberData::Get(state);
	UnaryExecutor::Execute<string_t, int64_t>(args.data[0], result, [&](string_t text) -> optional<int64_t> {
		int64_t value;
		if (!text.GetSize()) {
			return nullopt;
		}
		if (!ParseNumber(model, text, value)) {
			if constexpr (TRY_PARSE) {
				return nullopt;
			}
			throw InvalidInputException("Invalid input for Oracle TO_NUMBER");
		}
		return value;
	});
}

} // namespace

void RegisterNumberFormat(BuiltinFunctions &loader) {
	ScalarFunction text(Identifier("__ora_text"), {LogicalType::ANY}, LogicalType::VARCHAR, nullptr);
	text.SetBindExpressionCallback(BindPlainText);
	text.SetFallible();
	loader.AddFunction(std::move(text));
	ScalarFunction fn(Identifier("__ora_format_number"),
	                  vector<LogicalType> {LogicalType::ANY, LogicalType::VARCHAR, LogicalType::VARCHAR},
	                  LogicalType::VARCHAR, PrintNumber<int32_t>, BindNumber);
	fn.SetFallible();
	loader.AddFunction(std::move(fn));
	ScalarFunction plain(Identifier("__ora_number"), {LogicalType::ANY}, LogicalType::ANY, PlainNumber);
	plain.SetResolveTypesCallback(ResolvePlainNumber);
	plain.SetFallible();
	loader.AddFunction(std::move(plain));
	for (bool attempt : {false, true}) {
		ScalarFunction parse(Identifier(attempt ? "__ora_try_number" : "__ora_parse_number"),
		                     {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR},
		                     LogicalType::DECIMAL(18, 3), attempt ? ParseNumbers<true> : ParseNumbers<false>,
		                     BindParseNumber);
		parse.SetFallible();
		loader.AddFunction(std::move(parse));
	}
}

} // namespace oracle_compat
} // namespace duckdb
