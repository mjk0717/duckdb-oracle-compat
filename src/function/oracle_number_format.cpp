#include "oracle_format.hpp"
#include "duckdb/common/exception/binder_exception.hpp"

#include <charconv>
#include <cmath>

namespace duckdb {
namespace oracle_compat {
namespace {

enum class Sign { LEADING, PLUS, TRAILING, MINUS, BRACKETS };

struct NumberModel {
	Sign sign = Sign::LEADING;
	bool fill = false;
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
		width = whole.size() + (point != 0) + scale + currency + (sign == Sign::BRACKETS ? 2 : 1);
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
		return RenderNumber(model, digits, heap, out);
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
} // namespace

void RegisterNumberFormat(BuiltinFunctions &loader) {
	ScalarFunction fn(Identifier("__ora_format_number"),
	                  vector<LogicalType> {LogicalType::ANY, LogicalType::VARCHAR, LogicalType::VARCHAR},
	                  LogicalType::VARCHAR, PrintNumber<int32_t>, BindNumber);
	fn.SetFallible();
	loader.AddFunction(std::move(fn));
}

} // namespace oracle_compat
} // namespace duckdb
