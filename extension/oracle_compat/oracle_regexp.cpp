#include "duckdb/common/string_util.hpp"
#include "duckdb/common/vector/constant_vector.hpp"
#include "duckdb/common/vector/flat_vector.hpp"
#include "duckdb/common/vector/string_vector.hpp"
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

enum class RegexOp { COUNT, LIKE, INSTR, SUBSTR, REPLACE };

const char *RegexName(RegexOp op) {
	switch (op) {
	case RegexOp::LIKE:
		return "REGEXP_LIKE";
	case RegexOp::INSTR:
		return "REGEXP_INSTR";
	case RegexOp::SUBSTR:
		return "REGEXP_SUBSTR";
	case RegexOp::REPLACE:
		return "REGEXP_REPLACE";
	default:
		return "REGEXP_COUNT";
	}
}

// All positions are one-based Unicode code points. Keep the original input for anchors.
idx_t StartOffset(const StringPiece &text, double position, RegexOp op) {
	if (!(position >= 1) || !std::isfinite(position) || position != std::floor(position)) {
		throw InvalidInputException("%s position must be a positive integer", RegexName(op));
	}
	if (position > static_cast<double>(text.size())) {
		return text.size();
	}
	idx_t offset = 0;
	const auto skip = static_cast<idx_t>(position) - 1;
	for (idx_t i = 0; i < skip && offset < text.size(); i++) {
		offset += regexp_util::AdvanceOneUTF8Basic(text, offset);
	}
	return offset;
}

struct OraclePattern {
	OraclePattern(const string_t &pattern, const string_t &flags, RegexOp op)
	    : pattern_text(pattern.GetString()), flag_text(flags.GetString()) {
		RE2::Options options;
		options.set_log_errors(false);
		options.set_never_capture(op == RegexOp::COUNT || op == RegexOp::LIKE);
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
				throw InvalidInputException("Invalid %s match parameter. Expected i, c, n, m or x", RegexName(op));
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
			throw InvalidInputException("Invalid %s pattern: %s", RegexName(op), regex->error());
		}
		if (!regexp_util::CanExtractUTF8(regex.get())) {
			throw InvalidInputException("%s does not support byte matching with \\C", RegexName(op));
		}
	}

	int64_t Count(const string_t &source, double position) const {
		auto input = CreateStringPiece(source);
		auto offset = StartOffset(input, position, RegexOp::COUNT);
		if (offset >= input.size()) {
			return 0;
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

struct OracleRegexpState : public FunctionLocalState {
	explicit OracleRegexpState(RegexOp op_p) : op(op_p) {
	}
	RegexOp op;
	// Bound memory for column patterns and reuse compiled expressions across chunks.
	std::array<unique_ptr<OraclePattern>, 4> patterns;
	idx_t next = 0;

	const OraclePattern &Get(const string_t &pattern, const string_t &flags) {
		if (pattern.GetSize() > 512) {
			throw InvalidInputException("%s pattern exceeds 512 bytes", RegexName(op));
		}
		for (const auto &entry : patterns) {
			if (entry && CreateStringPiece(pattern) == entry->pattern_text &&
			    CreateStringPiece(flags) == entry->flag_text) {
				return *entry;
			}
		}
		auto &entry = patterns[next];
		entry = make_uniq<OraclePattern>(pattern, flags, op);
		next = (next + 1) % patterns.size();
		return *entry;
	}
};

template <RegexOp OP>
unique_ptr<FunctionLocalState> InitRegexp(ExpressionState &, const BoundFunctionExpression &,
                                          optional_ptr<const FunctionData>) {
	return make_uniq<OracleRegexpState>(OP);
}

void RegexpCount(DataChunk &args, ExpressionState &state, Vector &result) {
	if (args.size() == 0) {
		ConstantVector::SetNull(result, count_t(0));
		return;
	}
	auto &cache = ExecuteFunctionState::GetFunctionState(state)->Cast<OracleRegexpState>();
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
		optional_ptr<const OraclePattern> compiled;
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

// RE2 returns slices into the source. A fixed set of capture slots suffices for Oracle group numbers 0..9.
struct MatchCursor {
	MatchCursor(const OraclePattern &pattern_p, StringPiece text_p, idx_t start)
	    : pattern(pattern_p), text(text_p), offset(start) {
	}

	bool Next(int group) {
		if (offset > text.size()) {
			return false;
		}
		if (pattern.literal) {
			auto ptr = std::find(text.begin() + offset, text.end(), *pattern.literal);
			if (ptr == text.end()) {
				return false;
			}
			groups[0] = StringPiece(ptr, 1);
		} else if (!pattern.regex->Match(text, offset, text.size(), RE2::UNANCHORED, groups.data(), group + 1)) {
			return false;
		}
		offset = NumericCast<idx_t>(groups[0].end() - text.begin());
		if (groups[0].empty()) {
			offset += regexp_util::AdvanceOneUTF8Basic(text, offset);
		}
		return true;
	}

	// Only the requested match needs capture data. Zero starts a global replacement.
	bool Seek(idx_t occurrence, int group) {
		for (idx_t n = 1; n < occurrence; n++) {
			if (!Next(0)) {
				return false;
			}
		}
		return Next(group);
	}

	StringPiece Find(idx_t occurrence, int group) {
		if (group && (!pattern.regex || group > pattern.regex->NumberOfCapturingGroups())) {
			return {};
		}
		return Seek(occurrence, group) ? groups[group] : StringPiece();
	}

	const OraclePattern &pattern;
	StringPiece text;
	idx_t offset;
	std::array<StringPiece, 10> groups;
};

idx_t Occurrence(double value, RegexOp op) {
	const bool all = op == RegexOp::REPLACE;
	if (!std::isfinite(value) || value != std::floor(value) || value < (all ? 0 : 1)) {
		throw InvalidInputException("%s occurrence must be a %s integer", RegexName(op),
		                            all ? "nonnegative" : "positive");
	}
	// Larger values cannot match even a zero-width pattern at every character boundary.
	return static_cast<idx_t>(MinValue<double>(value, static_cast<double>(string_t::MAX_STRING_SIZE) + 2));
}

int Subexpression(double value, RegexOp op) {
	if (!(value >= 0 && value <= 9) || value != std::floor(value)) {
		throw InvalidInputException("%s subexpression must be an integer from 0 to 9", RegexName(op));
	}
	return static_cast<int>(value);
}

int64_t CharacterPosition(const StringPiece &input, const char *ptr) {
	if (!ptr) {
		return 0;
	}
	// Each UTF-8 code point contributes one byte that is not a continuation byte.
	return 1 + std::count_if(input.begin(), ptr, [](char c) { return (static_cast<uint8_t>(c) & 0xc0) != 0x80; });
}

// Split a replacement into literal runs and references once for a constant replacement.
// Offsets, rather than pointers, keep short inline strings safe when vectors are dictionary encoded.
struct Replacement {
	struct Piece {
		idx_t offset;
		idx_t length;
		int group;
	};

	void Parse(StringPiece value) {
		parts.clear();
		max_group = 0;
		idx_t first = 0;
		idx_t references = 0;
		for (idx_t i = 0; i + 1 < value.size(); i++) {
			if (value[i] != '\\') {
				continue;
			}
			auto c = value[i + 1];
			if (c != '\\' && (c < '1' || c > '9')) {
				continue;
			}
			if (first < i) {
				parts.push_back({first, i - first, 0});
			}
			if (c == '\\') {
				parts.push_back({i, 1, 0});
			} else {
				if (++references > 500) {
					throw InvalidInputException("REGEXP_REPLACE allows at most 500 replacement backreferences");
				}
				max_group = MaxValue(max_group, c - '0');
				parts.push_back({0, 0, c - '0'});
			}
			first = i + 2;
			i++;
		}
		if (first < value.size()) {
			parts.push_back({first, value.size() - first, 0});
		}
	}

	static void Append(string &out, const char *data, idx_t length) {
		if (!length) {
			return;
		}
		if (length > string_t::MAX_STRING_SIZE - out.size()) {
			throw OutOfRangeException("REGEXP_REPLACE result exceeds the maximum string size");
		}
		out.append(data, length);
	}

	bool Run(MatchCursor &cursor, StringPiece replacement, idx_t occurrence, string &out) const {
		auto &text = cursor.text;
		if (!cursor.Seek(occurrence, max_group)) {
			return false;
		}
		idx_t copied = 0;
		out.clear();
		do {
			const auto &match = cursor.groups[0];
			const auto begin = NumericCast<idx_t>(match.begin() - text.begin());
			Append(out, text.begin() + copied, begin - copied);
			for (auto &part : parts) {
				if (part.group) {
					auto &capture = cursor.groups[part.group];
					Append(out, capture.data(), capture.size());
				} else {
					Append(out, replacement.data() + part.offset, part.length);
				}
			}
			copied = begin + match.size();
		} while (!occurrence && cursor.Next(max_group));
		Append(out, text.begin() + copied, text.size() - copied);
		return true;
	}

	int max_group = 0;
	vector<Piece> parts;
};

// Omitted arguments have defaults. Explicit SQL NULL propagates for numeric arguments only.
template <class T>
struct RegexArgument {
	RegexArgument(DataChunk &args, idx_t column) {
		if (column < args.ColumnCount()) {
			values.emplace(args.data[column]);
			constant = args.data[column].GetVectorType() == VectorType::CONSTANT_VECTOR;
		}
	}
	bool IsNull(idx_t row) const {
		return values && !(*values)[row].IsValid();
	}
	T Get(idx_t row, T fallback) const {
		return values && (*values)[row].IsValid() ? (*values)[row].GetValue() : fallback;
	}
	optional<VectorIterator<T>> values;
	bool constant = true;
};

template <RegexOp OP, class RESULT>
void RegexpSearch(DataChunk &args, ExpressionState &state, Vector &result) {
	constexpr bool replace = OP == RegexOp::REPLACE;
	constexpr bool instr = OP == RegexOp::INSTR;
	constexpr bool like = OP == RegexOp::LIKE;
	constexpr idx_t absent = 7;
	if (args.size() == 0) {
		ConstantVector::SetNull(result, count_t(0));
		return;
	}
	auto &cache = ExecuteFunctionState::GetFunctionState(state)->Cast<OracleRegexpState>();
	auto sources = args.data[0].Values<string_t>();
	auto patterns = args.data[1].Values<string_t>();
	RegexArgument<string_t> replacements(args, replace ? 2 : absent);
	RegexArgument<double> positions(args, like ? absent : replace ? 3 : 2);
	RegexArgument<double> occurrences(args, like ? absent : replace ? 4 : 3);
	RegexArgument<double> options(args, instr ? 4 : absent);
	RegexArgument<string_t> flags(args, like ? 2 : OP == RegexOp::SUBSTR ? 4 : 5);
	RegexArgument<double> subexpressions(args, instr ? 6 : OP == RegexOp::SUBSTR ? 5 : absent);

	auto writer = FlatVector::Writer<RESULT>(result, args.size());
	const bool fixed_pattern = flags.constant && args.data[1].GetVectorType() == VectorType::CONSTANT_VECTOR;
	optional_ptr<const OraclePattern> compiled;
	Replacement rewrite;
	bool parsed = false;
	string output;
	for (idx_t row = 0; row < args.size(); row++) {
		if (!sources[row].IsValid() || !sources[row].GetValue().GetSize() || positions.IsNull(row) ||
		    occurrences.IsNull(row) || options.IsNull(row) || subexpressions.IsNull(row)) {
			writer.WriteNull();
			continue;
		}
		const auto &source = sources[row].GetValue();
		if (!patterns[row].IsValid() || !patterns[row].GetValue().GetSize()) {
			if constexpr (replace) {
				writer.WriteValue(StringVector::AddString(result, source));
			} else {
				writer.WriteNull();
			}
			continue;
		}
		if (!compiled || !fixed_pattern) {
			compiled = cache.Get(patterns[row].GetValue(), flags.Get(row, string_t("")));
		}
		const auto input = CreateStringPiece(source);
		if constexpr (like) {
			if (compiled->literal) {
				writer.WriteValue(std::find(input.begin(), input.end(), *compiled->literal) != input.end());
			} else {
				writer.WriteValue(compiled->regex->Match(input, 0, input.size(), RE2::UNANCHORED, nullptr, 0));
			}
			continue;
		}
		const auto offset = StartOffset(input, positions.Get(row, 1), OP);
		const auto occurrence = Occurrence(occurrences.Get(row, replace ? 0 : 1), OP);
		MatchCursor cursor(*compiled, input, offset);
		if constexpr (replace) {
			auto replacement = replacements.Get(row, string_t(""));
			auto piece = CreateStringPiece(replacement);
			if (!parsed || !replacements.constant) {
				rewrite.Parse(piece);
				parsed = true;
			}
			if (offset >= input.size() || !rewrite.Run(cursor, piece, occurrence, output)) {
				writer.WriteValue(StringVector::AddString(result, source));
			} else if (output.empty()) {
				writer.WriteNull();
			} else {
				writer.WriteValue(StringVector::AddString(result, output));
			}
		} else if constexpr (!like) {
			auto group = Subexpression(subexpressions.Get(row, 0), OP);
			auto match = offset < input.size() ? cursor.Find(occurrence, group) : StringPiece();
			if constexpr (instr) {
				const auto option = options.Get(row, 0);
				if (option != 0 && option != 1) {
					throw InvalidInputException("REGEXP_INSTR return option must be 0 or 1");
				}
				writer.WriteValue(match.data() ? CharacterPosition(input, option == 0 ? match.begin() : match.end())
				                               : 0);
			} else {
				if (match.empty()) {
					writer.WriteNull();
				} else {
					writer.WriteValue(StringVector::AddString(result, match.data(), match.size()));
				}
			}
		}
	}
}

template <RegexOp OP>
void RegisterRegex(ExtensionLoader &loader, const char *name, LogicalType result, scalar_function_t execute,
                   std::initializer_list<const char *> optional_arguments) {
	ScalarFunctionSet functions {Identifier(name)};
	for (idx_t extra = 0; extra <= optional_arguments.size(); extra++) {
		ScalarFunction function(vector<LogicalType> {}, result, execute);
		auto &signature = function.GetSignature();
		signature.AddParameter("source_char", LogicalType::VARCHAR);
		signature.AddParameter("pattern", LogicalType::VARCHAR);
		for (idx_t i = 0; i < extra; i++) {
			const string parameter = optional_arguments.begin()[i];
			const bool text = parameter == "match_param" || parameter == "replace_string";
			signature.AddParameter(Identifier(parameter), text ? LogicalType::VARCHAR : LogicalType::DOUBLE);
		}
		function.SetInitStateCallback(InitRegexp<OP>);
		function.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
		functions.AddFunction(std::move(function));
	}
	functions.SetFallible();
	loader.RegisterFunction(std::move(functions));
}

} // namespace

void RegisterOracleRegexp(ExtensionLoader &loader) {
	RegisterRegex<RegexOp::COUNT>(loader, "regexp_count", LogicalType::BIGINT, RegexpCount,
	                              {"position", "match_param"});
	RegisterRegex<RegexOp::LIKE>(loader, "regexp_like", LogicalType::BOOLEAN, RegexpSearch<RegexOp::LIKE, bool>,
	                             {"match_param"});
	RegisterRegex<RegexOp::INSTR>(loader, "regexp_instr", LogicalType::BIGINT, RegexpSearch<RegexOp::INSTR, int64_t>,
	                              {"position", "occurrence", "return_option", "match_param", "subexpr"});
	RegisterRegex<RegexOp::SUBSTR>(loader, "regexp_substr", LogicalType::VARCHAR,
	                               RegexpSearch<RegexOp::SUBSTR, string_t>,
	                               {"position", "occurrence", "match_param", "subexpr"});
	RegisterRegex<RegexOp::REPLACE>(loader, "__ora_regexp_replace", LogicalType::VARCHAR,
	                                RegexpSearch<RegexOp::REPLACE, string_t>,
	                                {"replace_string", "position", "occurrence", "match_param"});
}

} // namespace duckdb
