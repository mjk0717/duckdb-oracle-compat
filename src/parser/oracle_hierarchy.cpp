#include "oracle_query.hpp"

#include "duckdb/common/sql_identifier.hpp"
#include "duckdb/parser/expression/columnref_expression.hpp"
#include "duckdb/parser/query_node/select_node.hpp"
#include "duckdb/parser/statement/select_statement.hpp"
#include "duckdb/parser/tableref/basetableref.hpp"
#include "duckdb/parser/tableref/joinref.hpp"

namespace duckdb {
namespace oracle_compat {
namespace {

struct HierarchyBuilder {
	const Query &q;
	explicit HierarchyBuilder(const Query &query) : q(query) {
	}
	bool has_prior = false;
	vector<string> anchor;
	vector<string> step;
	vector<string> columns;
	vector<string> hidden;
	vector<string> keys;
	vector<string> relations;
	bool leaf = false;
	bool cycle = false;
	bool generator = false;
	bool depth_aggregates = true;

	// PRIOR and CONNECT_BY_ROOT bind to the next unary operand, not the entire comparison.
	idx_t OperandEnd(idx_t i, idx_t end) const {
		if (i >= end) {
			throw ParserException("Expected an operand after PRIOR or CONNECT_BY_ROOT");
		}
		if (q.Is(i, "(")) {
			return q.Next(i);
		}
		idx_t j = i + 1;
		while (j + 1 < end && q.Is(j, ".")) {
			j += 2;
		}
		if (j < end && q.Is(j, "(")) {
			j = q.Next(j);
		}
		return j;
	}

	string Key(const string &expr) {
		for (idx_t i = 0; i < keys.size(); i++) {
			if (keys[i] == expr) {
				return "__ora_parent.__ora_key" + to_string(i);
			}
		}
		auto name = "__ora_key" + to_string(keys.size());
		keys.push_back(expr);
		anchor.push_back(expr + " AS " + name);
		step.push_back(expr);
		return "__ora_parent." + name;
	}

	string Condition(idx_t begin, idx_t end) {
		string sql;
		auto chunk = begin;
		for (idx_t i = begin; i < end; i++) {
			if (i != begin && q.Is(i - 1, ".")) {
				continue;
			}
			if (q.Is(i, "prior")) {
				has_prior = true;
				auto next = OperandEnd(i + 1, end);
				sql += q.Text(chunk, i) + " " + Key(q.Text(i + 1, next)) + " ";
				chunk = next;
				i = next - 1;
			} else if (q.Is(i, "level")) {
				sql += q.Text(chunk, i) + " (__ora_parent.__ora_depth + 1) ";
				chunk = i + 1;
			} else if (q.Is(i, "connect_by_root") || q.Is(i, "sys_connect_by_path") || q.Is(i, "select")) {
				throw ParserException("Unsupported expression in CONNECT BY");
			}
		}
		return sql + q.Text(chunk, end);
	}

	string Carry(const string &value, const string &recursive) {
		auto name = "__ora_value" + to_string(hidden.size());
		anchor.push_back(value + " AS " + name);
		step.push_back(recursive.empty() ? "__ora_parent." + name : recursive);
		hidden.push_back(name);
		columns.push_back("__ora_parent." + name);
		return name;
	}

	string Path(idx_t begin, idx_t end) {
		idx_t comma = begin;
		while (comma < end && !q.Is(comma, ",")) {
			comma = q.Next(comma);
		}
		if (comma == begin || comma + 2 != end || q.parts[comma + 1].text.empty() ||
		    q.parts[comma + 1].text[0] != '\'') {
			throw ParserException("SYS_CONNECT_BY_PATH requires an expression and a literal separator");
		}
		auto value = q.parts[comma + 1].text + " || coalesce(CAST((" + q.Text(begin, comma) + ") AS VARCHAR), '')";
		auto name = "__ora_value" + to_string(hidden.size());
		return Carry(value, "__ora_parent." + name + " || " + value);
	}

	// Only propagate a root, a previous value or a display path if a query actually requests it.
	string Output(idx_t begin, idx_t end) {
		string sql;
		idx_t chunk = begin;
		for (idx_t i = begin; i < end; i++) {
			if (i != begin && q.Is(i - 1, ".")) {
				continue;
			}
			if (q.Is(i, "connect_by_isleaf")) {
				leaf = true;
			} else if (q.Is(i, "connect_by_iscycle")) {
				cycle = true;
			} else if (q.Is(i, "connect_by_root") || q.Is(i, "prior")) {
				auto next = OperandEnd(i + 1, end);
				auto expr = q.Text(i + 1, next);
				auto name =
				    q.Is(i, "prior") ? Carry("CASE WHEN false THEN " + expr + " END", Key(expr)) : Carry(expr, "");
				sql += q.Text(chunk, i) + " " + name + " ";
				chunk = next;
				i = next - 1;
			} else if (q.Is(i, "sys_connect_by_path") && i + 1 < end && q.Is(i + 1, "(")) {
				auto close = q.parts[i + 1].close;
				sql += q.Text(chunk, i) + " " + Path(i + 2, close) + " ";
				chunk = close + 1;
				i = close;
			}
		}
		return sql + q.Text(chunk, end);
	}

	// A count or a simple aggregate of LEVEL needs neither the original payload nor traversal order.
	bool IsDepthAggregate(idx_t begin, idx_t end) const {
		if (end < begin + 4 || end > begin + 6 || !q.Is(begin + 1, "(") || q.Next(begin + 1) != begin + 4 ||
		    (end == begin + 6 && !q.Is(begin + 4, "as"))) {
			return false;
		}
		if (q.Is(begin, "count")) {
			return q.Is(begin + 2, "*") || q.Is(begin + 2, "1") || q.Is(begin + 2, "level");
		}
		return q.Is(begin + 2, "level") &&
		       (q.Is(begin, "sum") || q.Is(begin, "max") || q.Is(begin, "min") || q.Is(begin, "avg"));
	}

	string Projection(idx_t begin, idx_t end) {
		vector<string> items;
		vector<idx_t> stars;
		auto item = begin + 1;
		if (q.Is(item, "distinct") || q.Is(item, "all")) {
			item++;
		}
		auto prefix = q.Text(begin, item);
		for (idx_t i = item; i <= end; i = q.Next(i)) {
			if (i != end && !q.Is(i, ",")) {
				continue;
			}
			depth_aggregates = depth_aggregates && IsDepthAggregate(item, i);
			if (i == item + 1 && q.Is(item, "*")) {
				if (!relations.empty()) {
					for (auto &relation : relations) {
						items.push_back(relation + ".*");
					}
					if (i == end) {
						break;
					}
					item = i + 1;
					continue;
				}
				stars.push_back(items.size());
			} else if (relations.empty() && !generator && i == item + 3 && q.Is(item + 1, ".") && q.Is(item + 2, "*")) {
				stars.push_back(items.size());
			}
			auto expression = Output(item, i);
			if (((q.Is(item, "prior") || q.Is(item, "connect_by_root")) && OperandEnd(item + 1, i) == i) ||
			    (q.Is(item, "sys_connect_by_path") && q.Is(item + 1, "(") && q.Next(item + 1) == i)) {
				expression += " AS " + SQLQuotedIdentifier::ToString(q.Text(item, i));
			}
			items.push_back(std::move(expression));
			if (i == end) {
				break;
			}
			item = i + 1;
		}
		hidden.push_back("level");
		if (leaf) {
			hidden.push_back("connect_by_isleaf");
		}
		if (cycle) {
			hidden.push_back("connect_by_iscycle");
		}
		for (auto index : stars) {
			items[index] += " EXCLUDE (" + StringUtil::Join(hidden, ", ") + ")";
		}
		return prefix + " " + StringUtil::Join(items, ", ");
	}

	static Identifier DirectColumn(const ParsedExpression &expr, const string &alias) {
		if (expr.GetExpressionClass() != ExpressionClass::COLUMN_REF) {
			return {};
		}
		auto &names = expr.Cast<ColumnRefExpression>().ColumnNames();
		if (names.size() == 1 ||
		    (names.size() == 2 && StringUtil::CIEquals(SQLIdentifier::ToString(names[0]), alias))) {
			return names.back();
		}
		return {};
	}

	// A direct PRIOR column is the current row's value in both arms of the recursion.
	// Keep the outer aliases, and keep the physical row id for cycle detection even for duplicate keys.
	string KeyProjection(const string &projection, const string &alias) const {
		auto stmt = q.ParseNative(projection + ", " + StringUtil::Join(keys, ", "));
		auto &items = stmt->Cast<SelectStatement>().node->Cast<SelectNode>().select_list;
		if (items.size() <= keys.size()) {
			return "";
		}
		const auto projected = items.size() - keys.size();
		identifier_map_t<idx_t> available;
		for (idx_t key = 0; key < keys.size(); key++) {
			auto name = DirectColumn(*items[projected + key], alias);
			if (name.IsSet()) {
				available.emplace(name, key);
			}
		}
		vector<string> output {"__ora_parent.__ora_depth AS level"};
		identifier_set_t emitted;
		for (idx_t i = 0; i < projected; i++) {
			auto name = DirectColumn(*items[i], alias);
			if (!name.IsSet() || name == "rownum") {
				return "";
			}
			if (name == "level" || !emitted.insert(name).second) {
				continue;
			}
			const auto key = available.find(name);
			if (key == available.end()) {
				return "";
			}
			output.push_back("__ora_parent.__ora_key" + to_string(key->second) + " AS " +
			                 SQLIdentifier::ToString(name));
		}
		return StringUtil::Join(output, ", ");
	}
};

string TableAlias(const TableRef &ref) {
	if (!ref.alias.empty()) {
		return SQLIdentifier::ToString(ref.alias);
	}
	if (ref.type == TableReferenceType::BASE_TABLE) {
		return SQLIdentifier::ToString(ref.Cast<BaseTableRef>().Table());
	}
	return "";
}

// Preserve each qualified name across the CTE boundary even when several inputs share column names.
void JoinedAliases(const TableRef &ref, vector<string> &relations) {
	if (ref.type == TableReferenceType::JOIN) {
		auto &join = ref.Cast<JoinRef>();
		JoinedAliases(*join.left, relations);
		JoinedAliases(*join.right, relations);
		return;
	}
	auto name = TableAlias(ref);
	if (name.empty()) {
		throw ParserException("Each joined input to CONNECT BY requires a table name or alias");
	}
	relations.push_back(std::move(name));
}

string SeriesEnd(const Query &q, idx_t begin, idx_t end) {
	while (begin < end && q.Is(begin, "(") && q.Next(begin) == end) {
		begin++;
		end--;
	}
	if (begin + 2 >= end || !q.Is(begin, "level") || (!q.Is(begin + 1, "<=") && !q.Is(begin + 1, "<"))) {
		return "";
	}
	for (idx_t i = begin + 2; i < end; i = q.Next(i)) {
		if (q.Is(i, "and") || q.Is(i, "or") || q.Is(i, "prior") || q.Is(i, "level")) {
			return "";
		}
	}
	// The root is emitted even when the bound is NULL or less than one.
	const auto value = q.Text(begin + 2, end);
	const auto last = q.Is(begin + 1, "<=") ? "floor(" + value + ")" : "ceil(" + value + ") - 1";
	return "greatest(1::BIGINT, coalesce(CAST((" + last + ") AS BIGINT), 1::BIGINT))";
}

} // namespace

string Query::Hierarchy(idx_t begin, idx_t from, idx_t where, idx_t start, idx_t connect, idx_t tail, idx_t end,
                        const JoinSQL &joined) const {
	const auto first = MinValue(start, connect);
	const auto source_end = MinValue(where, first);
	const auto link_end = MinValue(start > connect ? start : tail, tail);
	const bool nocycle = Is(connect + 2, "nocycle");
	auto link = connect + (nocycle ? 3 : 2);
	if ((where < end && where >= first) || link >= link_end || (from < end && from + 1 >= source_end)) {
		throw ParserException("Invalid clause order in CONNECT BY");
	}
	string source = !joined.source.empty() ? joined.source : (from < end ? Text(from + 1, source_end) : "dual");
	HierarchyBuilder h(*this);
	auto stmt = ParseNative("SELECT * FROM " + source);
	auto &ref = *stmt->Cast<SelectStatement>().node->Cast<SelectNode>().from_table;
	auto alias = TableAlias(ref);
	if (alias.empty()) {
		alias = "__ora_input";
	}
	string fields = "*";
	if (ref.type == TableReferenceType::JOIN) {
		JoinedAliases(ref, h.relations);
		vector<string> inputs;
		for (auto &relation : h.relations) {
			inputs.push_back(relation + " AS " + relation);
		}
		fields = StringUtil::Join(inputs, ", ");
	}
	string anchor_filter;
	if (start != end) {
		const auto until = start < connect ? connect : tail;
		if (start + 2 >= until) {
			throw ParserException("START WITH requires a condition");
		}
		anchor_filter = " WHERE (" + Text(start + 2, until) + ")";
	}

	string order;
	idx_t suffix = tail;
	if (Is(tail, "order") && Is(tail + 1, "siblings") && Is(tail + 2, "by")) {
		suffix = tail + 3;
		while (suffix < end && !Is(suffix, "limit") && !Is(suffix, "offset") && !Is(suffix, "fetch")) {
			suffix = Next(suffix);
		}
		if (suffix == tail + 3) {
			throw ParserException("ORDER SIBLINGS BY requires a sort expression");
		}
		order = "ORDER BY " + Text(tail + 3, suffix);
	}
	const auto bound = SeriesEnd(*this, link, link_end);
	h.generator = !bound.empty();
	string filter;
	if (where < end) {
		auto predicates = h.Output(where + 1, first);
		if (!joined.source.empty() && !h.anchor.empty()) {
			throw ParserException("Use an inline view for PRIOR or path filters combined with (+)");
		}
		filter = joined.source.empty() ? " WHERE " + predicates : joined.filter;
	}
	auto modifiers = h.Output(suffix, end);
	auto projection = h.Projection(begin, MinValue(from, source_end));
	if (h.cycle && !nocycle) {
		throw ParserException("CONNECT_BY_ISCYCLE requires NOCYCLE");
	}
	if (h.generator) {
		if ((from != end && !Is(from + 1, "dual")) || !h.relations.empty() || !order.empty() || !h.anchor.empty()) {
			throw ParserException("Simple CONNECT BY LEVEL generation requires DUAL and a numeric bound");
		}
		if (!anchor_filter.empty()) {
			source = "(SELECT * FROM " + source + anchor_filter + ") AS " + alias;
		}
		string generated = "value::INTEGER AS level";
		if (h.leaf) {
			if (link + 3 != link_end || Is(link + 2, "subquery")) {
				throw ParserException("CONNECT_BY_ISLEAF with DUAL requires a literal or parameter bound");
			}
			generated += ", (value = " + bound + ")::INTEGER AS connect_by_isleaf";
		}
		if (h.cycle) {
			generated += ", 0 AS connect_by_iscycle";
		}
		return projection + " FROM " + source + " CROSS JOIN (SELECT " + generated +
		       " FROM generate_series(1::BIGINT, " + bound + ") AS s(value)) AS __ora_seq" + filter + " " + modifiers;
	}

	const auto condition = h.Condition(link, link_end);
	if (!h.has_prior) {
		throw ParserException("CONNECT BY requires PRIOR or a bounded LEVEL generator");
	}
	const auto id = alias + ".__ora_id";
	const string trail = "__ora_parent.__ora_trail";
	const auto seen = "list_contains(" + trail + ", " + id + ")";
	auto next_trail = "list_append(" + trail + ", " + id + ")";
	if (!nocycle) {
		next_trail = "CASE WHEN " + seen + " THEN error('CONNECT BY loop in user data') ELSE " + next_trail + " END";
	}
	if (h.leaf || h.cycle) {
		const auto child = "SELECT 1 FROM __ora_source AS " + alias + " WHERE (" + condition + ")";
		if (h.leaf) {
			h.columns.push_back("CASE WHEN EXISTS (" + child + (nocycle ? " AND NOT " + seen : "") +
			                    ") THEN 0 ELSE 1 END AS connect_by_isleaf");
		}
		if (h.cycle) {
			h.columns.push_back("CASE WHEN EXISTS (" + child + " AND " + seen +
			                    ") THEN 1 ELSE 0 END AS connect_by_iscycle");
		}
	}
	// Keep the working table narrow. A row number identifies a physical row even when join keys are duplicated.
	// Lexicographic ancestry order yields depth-first output, with the requested ordering among siblings.
	const bool simple_walk = tail == end && filter.empty() && h.columns.empty() && h.relations.empty();
	// Only the implicit traversal sort of a plain walk is eligible for removal by an outer aggregate.
	const string source_name = simple_walk ? "__ora_walk_source" : "__ora_source";
	const auto input = source_name + " AS " + alias;
	auto sql = projection + " FROM (WITH RECURSIVE " + source_name + " AS MATERIALIZED (SELECT " + fields +
	           ", row_number() OVER (" + order + ") AS __ora_id FROM " + source + "), __ora_tree AS (SELECT " + id +
	           " AS __ora_node, 1::INTEGER AS __ora_depth, [" + id + "] AS __ora_trail, " +
	           StringUtil::Join(h.anchor, ", ") + " FROM " + input + anchor_filter + " UNION ALL SELECT " + id +
	           ", __ora_parent.__ora_depth + 1, " + next_trail + ", " + StringUtil::Join(h.step, ", ") +
	           " FROM __ora_tree AS __ora_parent JOIN " + input + " ON (" + condition + ")" +
	           (nocycle ? " AND NOT " + seen : "") + ")";
	if (h.depth_aggregates && filter.empty() && tail == end && h.columns.empty()) {
		return sql + " SELECT __ora_depth AS level FROM __ora_tree) AS " + alias;
	}
	const auto key_projection = simple_walk ? h.KeyProjection(projection, alias) : "";
	if (!key_projection.empty()) {
		sql += " SELECT " + key_projection + " FROM __ora_tree AS __ora_parent";
	} else {
		sql += " SELECT __ora_data.* EXCLUDE (__ora_id), __ora_parent.__ora_depth AS level";
		if (!h.columns.empty()) {
			sql += ", " + StringUtil::Join(h.columns, ", ");
		}
		sql += " FROM __ora_tree AS __ora_parent JOIN " + source_name +
		       " AS __ora_data ON __ora_data.__ora_id = __ora_parent.__ora_node";
	}
	bool ordered = !Is(suffix, "order") && !Is(suffix, "group") && !Is(suffix, "having");
	for (idx_t i = begin; !ordered && i < first; i++) {
		ordered = Is(i, "rownum");
	}
	if (ordered) {
		sql += " ORDER BY __ora_parent.__ora_trail";
	}
	sql += ") AS " + alias;
	return sql + filter + " " + modifiers;
}

} // namespace oracle_compat
} // namespace duckdb
