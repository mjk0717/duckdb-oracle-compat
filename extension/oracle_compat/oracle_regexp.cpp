#include "duckdb/common/string_util.hpp"
#include "duckdb/common/vector/constant_vector.hpp"
#include "duckdb/common/vector/flat_vector.hpp"
#include "duckdb/common/vector_operations/binary_executor.hpp"
#include "duckdb/common/vector_operations/ternary_executor.hpp"
#include "duckdb/common/vector_operations/unary_executor.hpp"
#include "duckdb/execution/expression_executor_state.hpp"
#include "duckdb/function/scalar/regexp.hpp"
#include "duckdb/main/extension/extension_loader.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace duckdb {
namespace {

using duckdb_re2::RE2;
using duckdb_re2::StringPiece;
using regexp_util::CreateStringPiece;

// Keep escaped whitespace and bracket expressions intact in extended mode.
string StripPatternSpaces(const string &pattern) {
	string result;
	bool in_class = false;
	idx_t first_class_char = 0;
	for (idx_t i = 0; i < pattern.size(); i++) {
		const auto c = pattern[i];
		if (c == '\\' && i + 1 < pattern.size()) {
			result += c;
			result += pattern[++i];
			continue;
		}
		if (in_class) {
			if (c == '[' && i + 1 < pattern.size() && pattern[i + 1] == ':') {
				const auto end = pattern.find(":]", i + 2);
				if (end != string::npos) {
					result.append(pattern, i, end + 2 - i);
					i = end + 1;
					continue;
				}
			}
			if (c == ']' && i > first_class_char) {
				in_class = false;
			}
		} else if (c == '[') {
			in_class = true;
			first_class_char = i + 1 + (i + 1 < pattern.size() && pattern[i + 1] == '^');
		} else if (StringUtil::CharacterIsSpace(c)) {
			continue;
		}
		result += c;
	}
	return result;
}

struct CountPattern {
	CountPattern(const string_t &pattern, const string_t &flags)
	    : pattern_text(pattern.GetString()), flag_text(flags.GetString()) {
		RE2::Options options;
		options.set_log_errors(false);
		options.set_never_capture(true);
		bool multiline = false;
		bool extended = false;
		for (const auto flag : flag_text) {
			switch (flag) {
			case 'i':
			case 'c':
				options.set_case_sensitive(flag == 'c');
				break;
			case 'm':
				multiline = true;
				break;
			case 'n':
				options.set_dot_nl(true);
				break;
			case 'x':
				extended = true;
				break;
			default:
				throw InvalidInputException("Invalid REGEXP_COUNT match parameter. Expected i, c, n, m or x");
			}
		}
		auto expression = extended ? StripPatternSpaces(pattern_text) : pattern_text;
		// A single ASCII delimiter cannot match inside a multibyte character.
		if (expression.size() == 1 && options.case_sensitive() && static_cast<uint8_t>(expression[0]) < 128 &&
		    expression.find_first_of(R"(\.^$|?*+()[]{})") == string::npos) {
			literal = expression[0];
			return;
		}
		if (multiline) {
			expression.insert(0, "(?m)");
		}
		regex = make_uniq<RE2>(expression, options);
		if (!regex->ok()) {
			throw InvalidInputException("Invalid REGEXP_COUNT pattern: %s", regex->error());
		}
		if (!regexp_util::CanExtractUTF8(regex.get())) {
			throw InvalidInputException("REGEXP_COUNT does not support byte matching with \\C");
		}
	}

	int64_t Count(const string_t &source, double position) const {
		if (!(position >= 1) || !std::isfinite(position) || position != std::floor(position)) {
			throw InvalidInputException("REGEXP_COUNT position must be a positive integer");
		}
		auto input = CreateStringPiece(source);
		if (position > static_cast<double>(input.size())) {
			return 0;
		}
		idx_t offset = 0;
		const auto skip = static_cast<idx_t>(position) - 1;
		for (idx_t i = 0; i < skip; i++) {
			offset += regexp_util::AdvanceOneUTF8Basic(input, offset);
			if (offset >= input.size()) {
				return 0;
			}
		}
		if (literal) {
			return std::count(input.begin() + offset, input.end(), *literal);
		}
		// Match against the full input so that ^ is not reset after each match.
		int64_t count = 0;
		StringPiece match;
		while (offset <= input.size() && regex->Match(input, offset, input.size(), RE2::UNANCHORED, &match, 1)) {
			count++;
			offset = NumericCast<idx_t>(match.end() - input.begin());
			if (match.empty()) {
				offset += regexp_util::AdvanceOneUTF8Basic(input, offset);
			}
		}
		return count;
	}

	string pattern_text;
	string flag_text;
	optional<char> literal;
	unique_ptr<RE2> regex;
};

struct RegexpCountState : public FunctionLocalState {
	// Bound memory for column patterns and reuse compiled expressions across chunks.
	std::array<unique_ptr<CountPattern>, 4> patterns;
	idx_t next = 0;

	const CountPattern &Get(const string_t &pattern, const string_t &flags) {
		if (pattern.GetSize() > 512) {
			throw InvalidInputException("REGEXP_COUNT pattern exceeds 512 bytes");
		}
		for (const auto &entry : patterns) {
			if (entry && CreateStringPiece(pattern) == entry->pattern_text &&
			    CreateStringPiece(flags) == entry->flag_text) {
				return *entry;
			}
		}
		auto &entry = patterns[next];
		entry = make_uniq<CountPattern>(pattern, flags);
		next = (next + 1) % patterns.size();
		return *entry;
	}
};

unique_ptr<FunctionLocalState> InitRegexpCount(ExpressionState &, const BoundFunctionExpression &,
                                               optional_ptr<const FunctionData>) {
	return make_uniq<RegexpCountState>();
}

void RegexpCount(DataChunk &args, ExpressionState &state, Vector &result) {
	if (args.size() == 0) {
		ConstantVector::SetNull(result, count_t(0));
		return;
	}
	auto &cache = ExecuteFunctionState::GetFunctionState(state)->Cast<RegexpCountState>();
	const auto &sources = args.data[0];
	const auto &patterns = args.data[1];
	const bool has_flags = args.ColumnCount() == 4;
	const bool has_position = args.ColumnCount() >= 3;
	if (has_flags && args.data[3].GetVectorType() != VectorType::CONSTANT_VECTOR) {
		// A NULL match parameter selects the defaults, unlike a NULL source, pattern or position.
		auto texts = sources.Values<string_t>();
		auto expressions = patterns.Values<string_t>();
		auto positions = args.data[2].Values<double>();
		auto flags = args.data[3].Values<string_t>();
		auto writer = FlatVector::Writer<int64_t>(result, args.size());
		for (idx_t i = 0; i < args.size(); i++) {
			if (!texts[i].IsValid() || !expressions[i].IsValid() || !positions[i].IsValid() ||
			    !texts[i].GetValue().GetSize() || !expressions[i].GetValue().GetSize()) {
				writer.WriteNull();
				continue;
			}
			const auto option = flags[i].IsValid() ? flags[i].GetValue() : string_t("");
			const auto &compiled = cache.Get(expressions[i].GetValue(), option);
			writer.WriteValue(compiled.Count(texts[i].GetValue(), positions[i].GetValue()));
		}
		return;
	}

	const auto flags = has_flags && !ConstantVector::IsNull(args.data[3])
	                       ? args.data[3].Values<string_t>()[0].GetValue()
	                       : string_t("");
	if (patterns.GetVectorType() == VectorType::CONSTANT_VECTOR) {
		if (ConstantVector::IsNull(patterns) || !patterns.Values<string_t>()[0].GetValue().GetSize()) {
			ConstantVector::SetNull(result, count_t(args.size()));
			return;
		}
		const auto pattern = patterns.Values<string_t>()[0].GetValue();
		optional_ptr<const CountPattern> compiled;
		auto count = [&](string_t text, double position) -> optional<int64_t> {
			if (!text.GetSize()) {
				return nullopt;
			}
			if (!compiled) {
				compiled = cache.Get(pattern, flags);
			}
			return compiled->Count(text, position);
		};
		if (has_position) {
			BinaryExecutor::Execute<string_t, double, int64_t>(sources, args.data[2], result, count);
		} else {
			UnaryExecutor::Execute<string_t, int64_t>(sources, result, [&](string_t text) { return count(text, 1); });
		}
		return;
	}

	auto count = [&](string_t text, string_t pattern, double position) -> optional<int64_t> {
		if (!text.GetSize() || !pattern.GetSize()) {
			return nullopt;
		}
		return cache.Get(pattern, flags).Count(text, position);
	};
	if (has_position) {
		TernaryExecutor::Execute<string_t, string_t, double, int64_t>(sources, patterns, args.data[2], result, count);
	} else {
		BinaryExecutor::Execute<string_t, string_t, int64_t>(
		    sources, patterns, result, [&](string_t text, string_t pattern) { return count(text, pattern, 1); });
	}
}

} // namespace

void RegisterOracleRegexp(ExtensionLoader &loader) {
	ScalarFunctionSet functions("regexp_count");
	for (idx_t arity = 2; arity <= 4; arity++) {
		ScalarFunction function(vector<LogicalType> {}, LogicalType::BIGINT, RegexpCount);
		auto &signature = function.GetSignature();
		signature.AddParameter("source_char", LogicalType::VARCHAR);
		signature.AddParameter("pattern", LogicalType::VARCHAR);
		if (arity >= 3) {
			signature.AddParameter("position", LogicalType::DOUBLE);
		}
		if (arity == 4) {
			signature.AddParameter("match_param", LogicalType::VARCHAR);
		}
		function.SetInitStateCallback(InitRegexpCount);
		function.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
		functions.AddFunction(std::move(function));
	}
	functions.SetFallible();
	loader.RegisterFunction(std::move(functions));
}

} // namespace duckdb
