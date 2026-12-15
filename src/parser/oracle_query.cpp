#include "oracle_query.hpp"
#include "duckdb/common/sql_identifier.hpp"
#include "duckdb/parser/oracle_interval.hpp"

#include "duckdb/parser/peg/compiled_grammar.hpp"
#include "duckdb/parser/peg/syntax_error.hpp"
#include "duckdb/parser/peg/tokenizer/parser_tokenizer.hpp"
#include "duckdb/parser/peg/transformer/peg_transformer.hpp"

namespace duckdb {
namespace oracle_compat {

// Enter only after a native grammar miss. Never dispatch generated SQL through extensions or this fallback again.
unique_ptr<SQLStatement> Query::ParseNative(const string &sql) const {
	ParserTokenizerBehavior behavior(sql);
	grammar.GetTokenizer().TokenizeInput(behavior);
	TokenIterator it(behavior);
	optional_idx failure;
	auto stmt = PEGTransformerFactory::TransformTopLevelStatement(it, options, grammar, failure);
	if (failure.IsValid()) {
		throw PEGSyntaxError::Create(it, 0, failure.GetIndex(), grammar, options);
	}
	if (!stmt || it.HasMoreStatements()) {
		throw ParserException("Expected a single statement in Oracle SQL translation");
	}
	return stmt;
}

string Query::Text(idx_t start, idx_t end) const {
	string result;
	for (idx_t i = start; i < end; i++) {
		if (!parts[i].text.empty()) {
			if (!result.empty() && !parts[i].adjacent) {
				result += ' ';
			}
			result += parts[i].text;
		}
	}
	return result;
}

// The second parse only sees the translated SQL. Keep the source of unaliased calls before that happens.
static void PreserveCallNames(Query &query, idx_t begin, idx_t end) {
	auto source = query.tokens.Source();
	if (!source) {
		return;
	}
	if (query.Is(begin, "distinct") && query.Is(begin + 1, "on") && query.Is(begin + 2, "(")) {
		begin = query.Next(begin + 2);
	} else if (query.Is(begin, "distinct") || query.Is(begin, "all") || query.Is(begin, "unique")) {
		begin++;
	}
	const auto offset = query.tokens.Position();
	while (begin < end) {
		auto item = begin;
		while (begin < end && !query.Is(begin, ",")) {
			begin = query.Next(begin);
		}
		const auto stop = begin++;
		if (item == stop || query.Is(item + 1, ":")) {
			continue;
		}
		const auto &last = query.tokens.GetToken(offset + stop - 1);
		if (last.text != ")") {
			continue;
		}
		bool rewritten = false;
		for (idx_t j = item; j < stop; j++) {
			if (query.Is(j, "subquery") || (query.Is(j, "columns") && query.Is(j + 1, "("))) {
				rewritten = false;
				break;
			}
			rewritten |= query.parts[j].text != query.tokens.GetToken(offset + j).text;
		}
		if (rewritten) {
			const auto start = query.tokens.GetToken(offset + item).offset;
			auto name = source->substr(start, last.offset + last.length - start);
			query.parts[stop - 1].text += " AS " + SQLQuotedIdentifier::ToString(name);
		}
	}
}

string Query::Select(idx_t begin, idx_t end) {
	idx_t from = end, where = end, start = end, connect = end, tail = end;
	bool outer = false;
	for (idx_t i = begin + 1; i < end; i = Next(i)) {
		if (Is(i, "from") && from == end && !Is(i - 1, "distinct")) {
			from = i;
		} else if (Is(i, "where") && where == end) {
			where = i;
		} else if (Is(i, "start") && Is(i + 1, "with")) {
			start = i;
		} else if (Is(i, "connect") && Is(i + 1, "by")) {
			connect = i;
		} else if ((Is(i, "group") && Is(i + 1, "by")) ||
		           (Is(i, "order") && (Is(i + 1, "by") || Is(i + 1, "siblings"))) || Is(i, "having") ||
		           Is(i, "qualify") || Is(i, "limit") || Is(i, "offset") || Is(i, "fetch")) {
			tail = i;
			break;
		}
	}
	const auto source_end = MinValue(tail, MinValue(start, connect));
	for (idx_t i = begin; i + 2 < end; i++) {
		if (Is(i, "(") && Is(i + 1, "+") && Is(i + 2, ")")) {
			if (i <= where || i >= source_end) {
				throw ParserException("Oracle (+) is only supported in WHERE predicates");
			}
			outer = true;
		}
	}
	PreserveCallNames(*this, begin + 1, MinValue(from, MinValue(where, source_end)));
	JoinSQL joined;
	if (outer) {
		changed = true;
		if (from >= where) {
			throw ParserException("Oracle (+) requires a FROM list");
		}
		joined = OuterJoin(begin, from, where, source_end);
	}
	if (connect != end) {
		changed = true;
		return Hierarchy(begin, from, where, start, connect, tail, end, joined);
	}
	if (outer) {
		return Text(begin, from) + " FROM " + joined.source + joined.filter + " " + Text(tail, end);
	}
	return Text(begin, end);
}

string Query::Rewrite(idx_t begin, idx_t end, idx_t depth) {
	if (depth > 64) {
		throw ParserException("Oracle query nesting is too deep");
	}
	// Rewrite inner query blocks independently. Leave ordinary expression parentheses intact.
	for (idx_t i = begin; i < end; i++) {
		if (!Is(i, "(")) {
			continue;
		}
		const auto close = parts[i].close;
		if (Is(i + 1, "select") || Is(i + 1, "with") || Is(i + 1, "describe")) {
			parts[i].text = "(" + Rewrite(i + 1, close, depth + 1) + ")";
			parts[i].key = "subquery";
			for (idx_t j = i + 1; j <= close; j++) {
				parts[j].key.clear();
				parts[j].text.clear();
			}
			i = close;
		}
	}
	string result;
	idx_t block = begin;
	bool in_select = false;
	for (idx_t i = begin; i < end; i = Next(i)) {
		if (Is(i, "select") && !in_select) {
			if (i > block) {
				result += Text(block, i) + " ";
			}
			block = i;
			in_select = true;
		} else if ((in_select && (Is(i, "union") || Is(i, "except") || Is(i, "intersect"))) ||
		           (Is(i, "minus") && i > block && (in_select || Is(block, "subquery") || Is(block, "values")) &&
		            (Is(i + 1, "select") || Is(i + 1, "all") || Is(i + 1, "subquery") || Is(i + 1, "values")))) {
			changed |= Is(i, "minus");
			result += (in_select ? Select(block, i) : Text(block, i)) + " " +
			          (Is(i, "minus") ? "EXCEPT" : parts[i].text) + " ";
			block = i + 1;
			in_select = false;
		}
	}
	return result + (in_select ? Select(block, end) : Text(block, end));
}

static int Precision(const string &token) {
	if (token.size() != 1 || !StringUtil::CharacterIsDigit(token[0])) {
		throw ParserException("Expected a single digit for interval precision");
	}
	return token[0] - '0';
}

static void TranslateDifference(Query &query, idx_t open) {
	auto &parts = query.parts;
	const auto close = parts[open].close;
	idx_t j = close + 1;
	bool ym = query.Is(j, "year");
	if (!ym && !query.Is(j, "day"))
		return;
	j++;
	int leading = 2, scale = 6;
	if (query.Is(j, "(") && parts[j].close == j + 2) {
		leading = Precision(parts[j + 1].text);
		j += 3;
	}
	if (!query.Is(j, "to") || !query.Is(j + 1, ym ? "month" : "second"))
		return;
	j += 2;
	if (!ym && query.Is(j, "(") && parts[j].close == j + 2) {
		scale = Precision(parts[j + 1].text);
		if (scale > 6)
			throw ParserException("Oracle interval difference supports at most six fractional digits");
		j += 3;
	}
	idx_t split = close;
	for (idx_t k = open + 1; k < close; k = query.Next(k)) {
		if (query.Is(k, "-") && k > open + 1)
			split = k;
	}
	if (split >= close - 1)
		throw ParserException("An interval expression requires two datetime operands");
	// Keep each operand in the original token stream, including parameter positions and nested calls.
	parts[open].text = ym ? "__ora_between_ym(" : "__ora_between_ds(";
	parts[split].text = ",";
	parts[close].text = "," + to_string(leading) + "," + to_string(scale) + ")";
	for (idx_t k = close + 1; k < j; k++) {
		parts[k].text.clear();
		parts[k].key.clear();
	}
	query.changed = true;
}

static void TranslateIntervals(Query &query) {
	auto &parts = query.parts;
	for (idx_t i = 0; i + 1 < parts.size(); i++) {
		if (query.Is(i, "("))
			TranslateDifference(query, i);
		if (!query.Is(i, "interval"))
			continue;
		const auto &value = parts[i + 1].text;
		const bool literal = value.size() >= 2 && value.front() == '\'' && value.back() == '\'';
		auto j = i + 1 + (literal ? 1 : 0);
		if (j >= parts.size())
			continue;
		auto first = IntervalField(parts[j].key);
		if (first == Field::NONE)
			continue;
		++j;
		auto last = first;
		int precision = 2, scale = 6;
		bool specified = false;
		if (query.Is(j, "(")) {
			auto end = parts[j].close;
			if (end == j + 4 && first == Field::SECOND && query.Is(j + 2, ",")) {
				scale = Precision(parts[j + 3].text);
			} else if (end != j + 2) {
				throw ParserException("Invalid Oracle interval precision");
			}
			precision = Precision(parts[j + 1].text);
			j = end + 1;
			specified = true;
		}
		if (query.Is(j, "to") && j + 1 < parts.size()) {
			last = IntervalField(parts[j + 1].key);
			if (first >= last || last == Field::NONE)
				throw ParserException("Invalid trailing interval field");
			j += 2;
			if (last == Field::SECOND && query.Is(j, "(") && parts[j].close == j + 2) {
				scale = Precision(parts[j + 1].text);
				j += 3;
			}
		} else if (!specified) {
			continue;
		}
		CheckFields(first, last, precision, scale);
		if (literal) {
			IntervalReader reader(std::string_view(value.data() + 1, value.size() - 2));
			auto parsed = reader.Read(first, last, precision, scale);
			// Only a canonical value produced by the interval formatter reaches the second parse.
			parts[i].text = "INTERVAL '" + Interval::ToString(parsed) + "'";
		}
		for (idx_t k = i + 1; k < j; k++) {
			parts[k].text.clear();
			parts[k].key.clear();
		}
		parts[i].close = j - 1;
		query.changed = true;
		i = j - 1;
	}
}

// Only entered on a grammar miss. Rewrite innermost calls first and preserve parameter slots.
static void TranslateConversions(Query &query) {
	auto &parts = query.parts;
	for (idx_t i = parts.size(); i-- > 0;) {
		if (query.Is(i, "unique") && i && query.Is(i - 1, "select")) {
			parts[i].text = "DISTINCT";
			query.changed = true;
			continue;
		}
		if (!query.Is(i + 1, "(") || (i && query.Is(i - 1, "."))) {
			continue;
		}
		const auto close = parts[i + 1].close;
		auto begin = i + 2;
		if (query.Is(i, "json_object")) {
			// VALUE separates a key and its expression. Leave nested calls and columns named value intact.
			bool key = true;
			for (auto j = begin; j < close; j = query.Next(j)) {
				if (query.Is(j, ",")) {
					key = true;
				} else if (key && query.Is(j, "key") && (j == begin || query.Is(j - 1, ",")) &&
				           !query.Is(j + 1, "value")) {
					parts[j].text.clear();
				} else if (key && query.Is(j, "value") && j > begin && !query.Is(j - 1, ",") && !query.Is(j - 1, ".")) {
					parts[j].text = ",";
					query.changed = true;
					key = false;
				}
			}
			continue;
		}
		const bool validate = query.Is(i, "validate_conversion");
		const bool json = query.Is(i, "json_value");
		if (!validate && !json && !query.Is(i, "to_number") && !query.Is(i, "to_date") &&
		    !query.Is(i, "to_timestamp") && !query.Is(i, "to_timestamp_tz") && !query.Is(i, "to_binary_double") &&
		    !query.Is(i, "to_binary_float")) {
			continue;
		}
		auto split = begin;
		while (split < close && !query.Is(split, validate ? "as" : json ? "returning" : "default")) {
			split = query.Next(split);
		}
		if (split <= begin || split + 1 >= close) {
			continue;
		}
		auto value = query.Text(begin, split);
		string replacement;
		if (json) {
			replacement = "try_cast(json_value(" + value + ") AS " + query.Text(split + 1, close) + ")";
		} else {
			string type;
			idx_t tail;
			if (validate) {
				// A simple reference is safe to test for NULL without evaluating a function twice.
				if (split != begin + 1 && !(split == begin + 3 && query.Is(begin + 1, "."))) {
					throw ParserException("VALIDATE_CONVERSION requires a column, literal or parameter");
				}
				type = parts[split + 1].key;
				tail = split + 2;
			} else {
				if (!query.Is(split + 1, "null") || !query.Is(split + 2, "on") || !query.Is(split + 3, "conversion") ||
				    !query.Is(split + 4, "error") || split + 5 > close) {
					throw ParserException("Only DEFAULT NULL ON CONVERSION ERROR is supported");
				}
				type = parts[i].key.substr(3);
				tail = split + 5;
			}
			if (tail != close && !query.Is(tail, ",")) {
				throw ParserException("Expected a conversion format after the type");
			}
			if (type == "binary_double" || type == "binary_float") {
				if (tail != close) {
					throw ParserException("Binary float conversion does not support format models");
				}
				replacement = "try_cast(" + value + " AS " + type + ")";
			} else if (type == "date" || type == "number" || type == "timestamp" || type == "timestamp_tz") {
				replacement = "__ora_nullable_" + type + "(" + value + query.Text(tail, close) + ")";
			} else {
				throw ParserException("Unsupported VALIDATE_CONVERSION target");
			}
			if (validate) {
				replacement =
				    "(CASE WHEN (" + value + ") IS NULL OR " + replacement + " IS NOT NULL THEN 1 ELSE 0 END)";
			}
		}
		parts[i].text = std::move(replacement);
		parts[i].key = "conversion";
		parts[i].close = close;
		for (idx_t j = i + 1; j <= close; j++) {
			parts[j].text.clear();
			parts[j].key.clear();
		}
		query.changed = true;
	}
}

// Preserve the original argument and order expressions. The PEG transformer handles them
// as ordinary AST children, including parameter positions and quoted identifiers.
static void TranslateAnalytics(Query &query) {
	auto &parts = query.parts;
	for (idx_t i = 0; i + 1 < parts.size(); i++) {
		if (!query.Is(i + 1, "(") || (i && query.Is(i - 1, "."))) {
			continue;
		}
		const auto close = parts[i + 1].close;
		auto j = close + 1;
		if (query.Is(j, "keep") && query.Is(j + 1, "(") && query.Is(j + 2, "dense_rank") &&
		    (query.Is(j + 3, "first") || query.Is(j + 3, "last")) && query.Is(j + 4, "order") &&
		    query.Is(j + 5, "by")) {
			if (!query.Is(i, "min") && !query.Is(i, "max") && !query.Is(i, "sum") && !query.Is(i, "avg") &&
			    !query.Is(i, "count") && !query.Is(i, "stddev") && !query.Is(i, "variance")) {
				throw ParserException("Unsupported aggregate for Oracle KEEP");
			}
			parts[i].text = "__ora_keep_" + parts[j + 3].key + "_" + parts[i].key;
			parts[i + 1].close = parts[j + 1].close;
			for (idx_t k = close; k < j + 4; k++) {
				parts[k].text.clear();
				parts[k].key.clear();
			}
			parts[j + 4].adjacent = false;
			query.changed = true;
			continue;
		}
		if (!query.Is(i, "first_value") && !query.Is(i, "last_value") && !query.Is(i, "lag") && !query.Is(i, "lead") &&
		    !query.Is(i, "nth_value")) {
			continue;
		}
		bool reverse = false;
		if (query.Is(i, "nth_value") && query.Is(j, "from") && (query.Is(j + 1, "first") || query.Is(j + 1, "last"))) {
			reverse = query.Is(j + 1, "last");
			j += 2;
		}
		string modifier;
		if ((query.Is(j, "ignore") || query.Is(j, "respect")) && query.Is(j + 1, "nulls")) {
			modifier = " " + parts[j].key + " NULLS";
			j += 2;
		}
		if (j == close + 1 || !query.Is(j, "over")) {
			continue;
		}
		if (reverse) {
			parts[i].text = "__ora_nth_last";
		}
		parts[close].text = modifier + ")";
		for (idx_t k = close + 1; k < j; k++) {
			parts[k].text.clear();
			parts[k].key.clear();
		}
		query.changed = true;
	}
}

unique_ptr<SQLStatement> TryParse(TokenIterator &tokens, ParserOptions &options, const CompiledGrammar &grammar) {
	const auto start = tokens.Position();
	auto end = start;
	bool candidate = false;
	for (; end < tokens.Size(); end++) {
		const auto &token = tokens.GetToken(end);
		if (token.type == TokenType::TERMINATOR || token.type == TokenType::END_OF_INPUT) {
			break;
		}
		if (end > start &&
		    ((StringUtil::CIEquals(token.text, "by") &&
		      StringUtil::CIEquals(tokens.GetToken(end - 1).text, "connect")) ||
		     StringUtil::CIEquals(token.text, "unique") || StringUtil::CIEquals(token.text, "validate_conversion") ||
		     StringUtil::CIEquals(token.text, "json_object") || StringUtil::CIEquals(token.text, "returning") ||
		     StringUtil::CIEquals(token.text, "conversion") || StringUtil::CIEquals(token.text, "minus") ||
		     StringUtil::CIEquals(token.text, "interval") ||
		     (tokens.GetToken(end - 1).text == ")" &&
		      (StringUtil::CIEquals(token.text, "day") || StringUtil::CIEquals(token.text, "year") ||
		       StringUtil::CIEquals(token.text, "keep") || StringUtil::CIEquals(token.text, "ignore") ||
		       StringUtil::CIEquals(token.text, "respect") ||
		       (StringUtil::CIEquals(token.text, "from") && end + 1 < tokens.Size() &&
		        (StringUtil::CIEquals(tokens.GetToken(end + 1).text, "first") ||
		         StringUtil::CIEquals(tokens.GetToken(end + 1).text, "last"))))) ||
		     (end >= start + 2 && token.text == ")" && tokens.GetToken(end - 1).text == "+" &&
		      tokens.GetToken(end - 2).text == "("))) {
			candidate = true;
		}
	}
	if (!candidate) {
		return nullptr;
	}
	Query query {options, grammar, tokens, {}};
	auto &parts = query.parts;
	vector<idx_t> open;
	idx_t parameter = 0;
	bool explicit_parameter = false;
	for (idx_t i = start; i < end; i++) {
		const auto &token = tokens.GetToken(i);
		const auto &raw = token.text;
		const auto index = parts.size();
		const bool adjacent =
		    i > start && tokens.GetToken(i - 1).offset + tokens.GetToken(i - 1).length == token.offset;
		parts.push_back({raw, StringUtil::Lower(raw), adjacent, index});
		if (raw == "(") {
			open.push_back(index);
		} else if (raw == ")") {
			if (open.empty()) {
				return nullptr;
			}
			parts[open.back()].close = index;
			open.pop_back();
		} else if (raw == "?") {
			// Predicate movement must not reorder anonymous parameter slots.
			parts.back().text = "$" + to_string(++parameter);
		} else if (!raw.empty() && raw[0] == '$' && token.type != TokenType::STRING_LITERAL) {
			explicit_parameter = true;
		}
	}
	if (!open.empty()) {
		return nullptr;
	}
	if (parameter && explicit_parameter) {
		throw ParserException("Cannot mix anonymous and explicit parameters in Oracle SQL");
	}
	TranslateIntervals(query);
	TranslateAnalytics(query);
	TranslateConversions(query);
	auto sql = query.Rewrite(0, parts.size(), 0);
	if (!query.changed) {
		return nullptr;
	}
	auto stmt = query.ParseNative(sql);
	const auto &first = tokens.GetToken(start);
	const auto &last = tokens.GetToken(end - 1);
	stmt->stmt_location = QueryLocation(first.offset, last.offset + last.length - first.offset);
	tokens.SetPosition(end);
	if (tokens.Current() && tokens.Current()->type == TokenType::TERMINATOR) {
		tokens.Advance();
	}
	return stmt;
}

} // namespace oracle_compat
} // namespace duckdb
