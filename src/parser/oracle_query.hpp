#pragma once

#include "duckdb/parser/parser.hpp"
#include "duckdb/parser/token_iterator.hpp"

namespace duckdb {
namespace oracle_compat {

unique_ptr<SQLStatement> TryParse(TokenIterator &tokens, ParserOptions &options, const CompiledGrammar &grammar);

// Token ranges are half-open. Quoted names and literals never match clause keywords.
struct Part {
	string text;
	string key;
	bool adjacent;
	idx_t close;
};

struct JoinSQL {
	string source;
	string filter;
};

struct Query {
	ParserOptions &options;
	const CompiledGrammar &grammar;
	const TokenIterator &tokens;
	vector<Part> parts;
	bool changed = false;

	unique_ptr<SQLStatement> ParseNative(const string &sql) const;
	string Text(idx_t start, idx_t end) const;
	string Rewrite(idx_t begin, idx_t end, idx_t depth);
	string Select(idx_t begin, idx_t end);
	JoinSQL OuterJoin(idx_t begin, idx_t from, idx_t where, idx_t tail) const;
	string Hierarchy(idx_t begin, idx_t from, idx_t where, idx_t start, idx_t connect, idx_t tail, idx_t end,
	                 const JoinSQL &joined) const;
	bool Is(idx_t i, const char *key) const {
		return i < parts.size() && parts[i].key == key;
	}
	idx_t Next(idx_t i) const {
		return parts[i].close + 1;
	}
};

} // namespace oracle_compat
} // namespace duckdb
