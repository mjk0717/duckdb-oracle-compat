#include "oracle_query.hpp"

#include "duckdb/parser/expression/columnref_expression.hpp"
#include "duckdb/parser/expression/conjunction_expression.hpp"
#include "duckdb/parser/parsed_expression_iterator.hpp"
#include "duckdb/parser/query_node/select_node.hpp"
#include "duckdb/parser/statement/select_statement.hpp"
#include "duckdb/parser/tableref/basetableref.hpp"
#include "duckdb/parser/tableref/joinref.hpp"

namespace duckdb {
namespace oracle_compat {
namespace {

struct JoinInput {
	Identifier name;
	unique_ptr<TableRef> table;
	unique_ptr<ParsedExpression> condition;
	vector<idx_t> dependencies;
};

void CollectTables(unique_ptr<TableRef> ref, vector<JoinInput> &tables) {
	if (ref->type == TableReferenceType::JOIN) {
		auto &join = ref->Cast<JoinRef>();
		if (!join.is_implicit) {
			throw ParserException("Cannot mix ANSI JOIN and Oracle (+) in the same query block");
		}
		CollectTables(std::move(join.left), tables);
		CollectTables(std::move(join.right), tables);
		return;
	}
	auto name = ref->alias;
	if (name.empty() && ref->type == TableReferenceType::BASE_TABLE) {
		name = ref->Cast<BaseTableRef>().Table();
	}
	if (name.empty()) {
		throw ParserException("An inline view in a (+) join needs an alias");
	}
	tables.push_back({name, std::move(ref), nullptr, {}});
}

void AppendPredicate(unique_ptr<ParsedExpression> &target, unique_ptr<ParsedExpression> predicate) {
	if (target) {
		target =
		    make_uniq<ConjunctionExpression>(ExpressionType::CONJUNCTION_AND, std::move(target), std::move(predicate));
	} else {
		target = std::move(predicate);
	}
}

struct Predicate {
	Identifier optional_table;
	vector<Identifier> others;
	bool restricted = false;
	idx_t markers = 0;

	void Inspect(ParsedExpression &expr, const Identifier &marker) {
		auto type = expr.GetExpressionType();
		if (type == ExpressionType::CONJUNCTION_OR || type == ExpressionType::COMPARE_IN ||
		    type == ExpressionType::COMPARE_NOT_IN || expr.GetExpressionClass() == ExpressionClass::SUBQUERY) {
			restricted = true;
		}
		if (expr.GetExpressionClass() == ExpressionClass::COLUMN_REF) {
			auto &names = expr.Cast<ColumnRefExpression>().ColumnNamesMutable();
			if (names.back() == marker) {
				if (names.size() < 3) {
					throw ParserException("Qualify the (+) column with its table alias");
				}
				names.pop_back();
				const auto &name = names[names.size() - 2];
				if (optional_table.IsSet() && optional_table != name) {
					throw ParserException("A predicate cannot mark both sides with (+)");
				}
				optional_table = name;
				markers++;
			} else if (names.size() >= 2) {
				others.push_back(names[names.size() - 2]);
			}
			return;
		}
		ParsedExpressionIterator::EnumerateChildren(expr, [&](ParsedExpression &child) { Inspect(child, marker); });
	}
};

struct JoinBuilder {
	vector<JoinInput> tables;
	identifier_map_t<idx_t> aliases;
	unique_ptr<ParsedExpression> filter;
	idx_t markers = 0;

	void Distribute(unique_ptr<ParsedExpression> expr, const Identifier &marker) {
		if (expr->GetExpressionType() == ExpressionType::CONJUNCTION_AND) {
			for (auto &child : expr->Cast<ConjunctionExpression>().GetChildrenMutable()) {
				Distribute(std::move(child), marker);
			}
			return;
		}
		Predicate predicate;
		predicate.Inspect(*expr, marker);
		if (!predicate.optional_table.IsSet()) {
			AppendPredicate(filter, std::move(expr));
			return;
		}
		if (predicate.restricted) {
			throw ParserException("Oracle (+) cannot be combined with OR, IN or a subquery in a predicate");
		}
		auto it = aliases.find(predicate.optional_table);
		if (it == aliases.end()) {
			throw ParserException("Unknown table alias for (+): %s", predicate.optional_table);
		}
		auto &target = tables[it->second];
		for (auto &name : predicate.others) {
			auto dep = aliases.find(name);
			if (dep == aliases.end() || dep->second == it->second) {
				throw ParserException("Invalid table reference in (+) predicate: %s", name);
			}
			target.dependencies.push_back(dep->second);
		}
		markers += predicate.markers;
		AppendPredicate(target.condition, std::move(expr));
	}

	unique_ptr<TableRef> Build(vector<idx_t> &order) {
		unique_ptr<TableRef> result;
		while (order.size() < tables.size()) {
			const auto before = order.size();
			for (idx_t i = 0; i < tables.size(); i++) {
				auto &input = tables[i];
				if (!input.table) {
					continue;
				}
				if (input.condition && input.dependencies.empty()) {
					throw ParserException("Oracle (+) requires a join predicate with a qualified preserved table");
				}
				bool ready = true;
				for (auto dep : input.dependencies) {
					if (tables[dep].table) {
						ready = false;
						break;
					}
				}
				if (!ready) {
					continue;
				}
				if (!result) {
					result = std::move(input.table);
					order.push_back(i);
					continue;
				}
				auto join = make_uniq<JoinRef>();
				join->left = std::move(result);
				join->right = std::move(input.table);
				if (input.condition) {
					join->type = JoinType::LEFT;
					join->condition = std::move(input.condition);
				} else {
					join->ref_type = JoinRefType::CROSS;
				}
				if (i < order.front()) {
					join->left.swap(join->right);
					if (join->type == JoinType::LEFT) {
						join->type = JoinType::RIGHT;
					}
					order.insert(order.begin(), i);
				} else {
					order.push_back(i);
				}
				result = std::move(join);
			}
			if (order.size() == before) {
				throw ParserException("Circular dependency between Oracle (+) joins");
			}
		}
		return result;
	}
};

} // namespace

JoinSQL Query::OuterJoin(idx_t begin, idx_t from, idx_t where, idx_t tail) const {
	// Use a fresh field suffix so the native expression parser handles precedence, AND, BETWEEN and nested calls.
	string marker = "__ora_optional";
	auto condition_text = StringUtil::Lower(Text(where, tail));
	while (condition_text.find(marker) != string::npos) {
		marker += "_";
	}
	string sql = "SELECT * " + Text(from, where) + " WHERE ";
	idx_t chunk = where + 1;
	idx_t markers = 0;
	for (idx_t i = chunk; i + 2 < tail; i++) {
		if (Is(i, "(") && Is(i + 1, "+") && Is(i + 2, ")")) {
			sql += Text(chunk, i) + "." + marker + " ";
			chunk = i + 3;
			i += 2;
			markers++;
		}
	}
	auto stmt = ParseNative(sql + Text(chunk, tail));
	auto &select = stmt->Cast<SelectStatement>().node->Cast<SelectNode>();
	if (!select.where_clause || !select.from_table) {
		throw ParserException("Expected a FROM list and WHERE clause for (+)");
	}
	JoinBuilder builder;
	CollectTables(std::move(select.from_table), builder.tables);
	for (idx_t i = 0; i < builder.tables.size(); i++) {
		if (!builder.aliases.emplace(builder.tables[i].name, i).second) {
			throw ParserException("Ambiguous table alias in Oracle (+) join: %s", builder.tables[i].name);
		}
	}
	builder.Distribute(std::move(select.where_clause), Identifier(marker));
	if (builder.markers != markers) {
		throw ParserException("Expected a qualified column before (+)");
	}
	vector<idx_t> order;
	auto joined = builder.Build(order);
	for (idx_t i = 0; i < order.size(); i++) {
		if (order[i] != i) {
			for (idx_t j = begin + 1; j < from; j = Next(j)) {
				if (Is(j, "*") && (j == begin + 1 || Is(j - 1, ",") || Is(j - 1, "distinct"))) {
					throw ParserException("List columns explicitly when (+) reorders the FROM list");
				}
			}
			break;
		}
	}
	JoinSQL result;
	result.source = joined->ToString();
	if (builder.filter) {
		result.filter = " WHERE " + builder.filter->ToString();
	}
	return result;
}

} // namespace oracle_compat
} // namespace duckdb
