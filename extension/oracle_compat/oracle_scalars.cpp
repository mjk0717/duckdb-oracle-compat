#include "duckdb/common/vector/flat_vector.hpp"
#include "duckdb/common/vector/string_vector.hpp"
#include "duckdb/common/vector_operations/binary_executor.hpp"
#include "duckdb/common/vector_operations/ternary_executor.hpp"
#include "duckdb/common/vector_operations/unary_executor.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "utf8proc.hpp"
#include "utf8proc_wrapper.hpp"

#include <cmath>
#include <string_view>

namespace duckdb {
namespace {

bool Continuation(char c) {
	return (static_cast<unsigned char>(c) & 0xc0) == 0x80;
}

template <bool BYTES>
int64_t FindOccurrence(string_t haystack, string_t needle, int64_t position, int64_t occurrence) {
	if (occurrence <= 0) {
		throw InvalidInputException("INSTR occurrence must be positive");
	}
	std::string_view text(haystack.GetData(), haystack.GetSize());
	std::string_view pattern(needle.GetData(), needle.GetSize());
	int64_t size = haystack.GetSize();
	if (!position || position > size || position < -size || occurrence > size || pattern.size() > text.size()) {
		return 0;
	}
	const bool reverse = position < 0;
	idx_t start = reverse ? size + position : position - 1;
	if constexpr (!BYTES) {
		if (reverse) {
			start = text.size();
			while (position < 0 && start) {
				if (!Continuation(text[--start])) {
					position++;
				}
			}
			if (position < 0) {
				return 0;
			}
		} else {
			start = 0;
			while (position > 1 && start < text.size()) {
				if (!Continuation(text[start++])) {
					position--;
				}
			}
			while (start < text.size() && Continuation(text[start])) {
				start++;
			}
		}
	}
	// Advance one start position so consecutive matches may overlap.
	while (true) {
		auto hit = reverse ? text.rfind(pattern, start) : text.find(pattern, start);
		if (hit == std::string_view::npos) {
			return 0;
		}
		if (--occurrence == 0) {
			if constexpr (BYTES) {
				return hit + 1;
			}
			int64_t index = 1;
			for (idx_t i = 0; i < hit; i++) {
				index += !Continuation(text[i]);
			}
			return index;
		}
		if (reverse && !hit) {
			return 0;
		}
		start = reverse ? hit - 1 : hit + 1;
	}
}

template <bool BYTES>
void Instr(DataChunk &args, ExpressionState &, Vector &result) {
	auto values = args.data[0].Values<string_t>();
	auto patterns = args.data[1].Values<string_t>();
	auto positions = args.data[2].Values<int64_t>();
	auto occurrences = args.data[3].Values<int64_t>();
	auto writer = FlatVector::Writer<int64_t>(result, args.size());
	for (idx_t i = 0; i < args.size(); i++) {
		if (!values[i].IsValid() || !patterns[i].IsValid() || !positions[i].IsValid() || !occurrences[i].IsValid() ||
		    !values[i].GetValue().GetSize() || !patterns[i].GetValue().GetSize()) {
			writer.WriteNull();
		} else {
			writer.WriteValue(FindOccurrence<BYTES>(values[i].GetValue(), patterns[i].GetValue(),
			                                        positions[i].GetValue(), occurrences[i].GetValue()));
		}
	}
}

void SubstrBytes(DataChunk &args, ExpressionState &, Vector &result) {
	TernaryExecutor::Execute<string_t, int64_t, int64_t, string_t>(
	    args.data[0], args.data[1], args.data[2], result,
	    [&](string_t input, int64_t offset, int64_t length) -> optional<string_t> {
		    int64_t size = input.GetSize();
		    auto begin = offset < 0 ? size + offset : (offset ? offset - 1 : 0);
		    if (begin < 0 || begin >= size || length <= 0) {
			    return nullopt;
		    }
		    auto end = begin + MinValue(length, size - begin);
		    auto data = input.GetData();
		    auto first = begin, last = end;
		    while (first < end && Continuation(data[first])) {
			    first++;
		    }
		    while (last > first && last < size && Continuation(data[last])) {
			    last--;
		    }
		    if (begin == first && end == last) {
			    return StringVector::AddString(result, data + begin, end - begin);
		    }
		    // Pad truncated UTF-8 characters so the result always remains valid VARCHAR.
		    auto out = StringVector::EmptyString(result, end - begin);
		    auto dest = out.GetDataWriteable();
		    memset(dest, ' ', end - begin);
		    memcpy(dest + (first - begin), data + first, last - first);
		    out.Finalize();
		    return out;
	    });
}

void AppendCodepoint(string &out, int cp) {
	char buf[4];
	int len;
	if (!Utf8Proc::CodepointToUtf8(cp, len, buf)) {
		throw InvalidInputException("Invalid Unicode code point");
	}
	out.append(buf, len);
}

void AppendEscape(string &out, int unit) {
	static constexpr char digits[] = "0123456789ABCDEF";
	out += '\\';
	for (int shift = 12; shift >= 0; shift -= 4) {
		out += digits[(unit >> shift) & 15];
	}
}

int ReadUnit(const char *&p, const char *end) {
	if (end - p < 5 || *p != '\\') {
		throw InvalidInputException("Expected a four-digit UNISTR escape");
	}
	p++;
	int unit = 0;
	for (int i = 0; i < 4; i++) {
		auto c = StringUtil::CharacterToUpper(*p++);
		if (!StringUtil::CharacterIsDigit(c) && (c < 'A' || c > 'F')) {
			throw InvalidInputException("Invalid UNISTR escape");
		}
		unit = unit * 16 + (c <= '9' ? c - '0' : c - 'A' + 10);
	}
	return unit;
}

enum class TextOp { INITCAP, ASCII_STR, UNI_STR };

template <TextOp OP>
void TransformText(DataChunk &args, ExpressionState &, Vector &result) {
	string out;
	UnaryExecutor::Execute<string_t, string_t>(args.data[0], result, [&](string_t text) -> optional<string_t> {
		out.clear();
		auto p = text.GetData();
		auto end = p + text.GetSize();
		bool initial = true;
		while (p < end) {
			if constexpr (OP == TextOp::UNI_STR) {
				if (*p != '\\') {
					out += *p++;
					continue;
				}
				if (end - p >= 2 && p[1] == '\\') {
					out += '\\';
					p += 2;
					continue;
				}
				int cp = ReadUnit(p, end);
				if (cp >= 0xd800 && cp <= 0xdbff) {
					int low = ReadUnit(p, end);
					if (low < 0xdc00 || low > 0xdfff) {
						throw InvalidInputException("Invalid UNISTR surrogate pair");
					}
					cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
				} else if (cp >= 0xdc00 && cp <= 0xdfff) {
					throw InvalidInputException("Unpaired UNISTR low surrogate");
				}
				AppendCodepoint(out, cp);
			} else {
				int len;
				int cp = Utf8Proc::UTF8ToCodepoint(p, len, end - p);
				if (cp < 0 || len <= 0) {
					throw InvalidInputException("Invalid UTF-8 input");
				}
				p += len;
				if constexpr (OP == TextOp::INITCAP) {
					auto category = utf8proc_category(cp);
					bool word = (category >= UTF8PROC_CATEGORY_LU && category <= UTF8PROC_CATEGORY_LO) ||
					            (category >= UTF8PROC_CATEGORY_ND && category <= UTF8PROC_CATEGORY_NO);
					AppendCodepoint(out, initial ? utf8proc_toupper(cp) : utf8proc_tolower(cp));
					initial = !word;
				} else if (cp < 128) {
					out += static_cast<char>(cp);
				} else if (cp <= 0xffff) {
					AppendEscape(out, cp);
				} else {
					AppendEscape(out, 0xd800 + ((cp - 0x10000) >> 10));
					AppendEscape(out, 0xdc00 + (cp & 1023));
				}
			}
		}
		if (out.empty()) {
			return nullopt;
		}
		return StringVector::AddString(result, out);
	});
}

template <bool LEFT, bool RIGHT>
void TrimCharacter(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<string_t, string_t, string_t>(
	    args.data[0], args.data[1], result, [&](string_t source, string_t token) -> optional<string_t> {
		    const auto width = token.GetSize();
		    if (!width) {
			    return nullopt;
		    }
		    const auto match = token.GetData();
		    if (width > 1) {
			    int bytes;
			    if (Utf8Proc::UTF8ToCodepoint(match, bytes, width) < 0 || static_cast<idx_t>(bytes) != width) {
				    throw InvalidInputException("Oracle TRIM requires one trim character");
			    }
		    }
		    const auto data = source.GetData();
		    idx_t begin = 0, end = source.GetSize();
		    if (LEFT) {
			    while (end - begin >= width && memcmp(data + begin, match, width) == 0) {
				    begin += width;
			    }
		    }
		    if (RIGHT) {
			    while (end - begin >= width && memcmp(data + end - width, match, width) == 0) {
				    end -= width;
			    }
		    }
		    if (end == begin) {
			    return nullopt;
		    }
		    return StringVector::AddString(result, data + begin, end - begin);
	    });
}

template <class T>
void Nanvl(DataChunk &args, ExpressionState &, Vector &result) {
	auto values = args.data[0].Values<T>();
	auto alternatives = args.data[1].Values<T>();
	auto writer = FlatVector::Writer<T>(result, args.size());
	for (idx_t i = 0; i < args.size(); i++) {
		if (!values[i].IsValid()) {
			writer.WriteNull();
		} else if (!std::isnan(values[i].GetValue())) {
			writer.WriteValue(values[i].GetValue());
		} else if (alternatives[i].IsValid()) {
			writer.WriteValue(alternatives[i].GetValue());
		} else {
			writer.WriteNull();
		}
	}
}

} // namespace

void RegisterOracleScalars(ExtensionLoader &loader) {
	auto add = [&](const char *name, vector<LogicalType> args, LogicalType output, scalar_function_t fn,
	               FunctionNullHandling null_handling = FunctionNullHandling::DEFAULT_NULL_HANDLING) {
		ScalarFunction f(Identifier(name), std::move(args), std::move(output), std::move(fn));
		f.SetNullHandling(null_handling);
		f.SetFallible();
		loader.RegisterFunction(std::move(f));
	};
	const auto text = LogicalType::VARCHAR;
	const auto integer = LogicalType::BIGINT;
	add("__ora_instr", {text, text, integer, integer}, integer, Instr<false>);
	add("__ora_instrb", {text, text, integer, integer}, integer, Instr<true>);
	add("__ora_substrb", {text, integer, integer}, text, SubstrBytes);
	add("__ora_trim", {text, text}, text, TrimCharacter<true, true>, FunctionNullHandling::SPECIAL_HANDLING);
	add("__ora_ltrim", {text, text}, text, TrimCharacter<true, false>, FunctionNullHandling::SPECIAL_HANDLING);
	add("__ora_rtrim", {text, text}, text, TrimCharacter<false, true>, FunctionNullHandling::SPECIAL_HANDLING);
	add("initcap", {text}, text, TransformText<TextOp::INITCAP>);
	add("asciistr", {text}, text, TransformText<TextOp::ASCII_STR>);
	add("unistr", {text}, text, TransformText<TextOp::UNI_STR>);
	ScalarFunctionSet nanvl(Identifier("nanvl"));
	for (auto type : {LogicalType::FLOAT, LogicalType::DOUBLE}) {
		ScalarFunction f(Identifier("nanvl"), {type, type}, type,
		                 type == LogicalType::FLOAT ? Nanvl<float> : Nanvl<double>);
		f.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
		nanvl.AddFunction(std::move(f));
	}
	loader.RegisterFunction(std::move(nanvl));
}

} // namespace duckdb
