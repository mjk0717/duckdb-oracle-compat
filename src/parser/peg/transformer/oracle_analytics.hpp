#pragma once

#include "duckdb/parser/expression/case_expression.hpp"
#include "duckdb/parser/expression/comparison_expression.hpp"
#include "duckdb/parser/expression/conjunction_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/operator_expression.hpp"
#include "duckdb/parser/expression/star_expression.hpp"
#include "duckdb/parser/expression/window_expression.hpp"

namespace duckdb {
namespace oracle_compat {

inline void PartitionOnly(const WindowExpression &window, const string &name) {
	if (!window.OrderBy().empty() || window.WindowStart() != WindowBoundary::UNBOUNDED_PRECEDING ||
	    window.WindowEnd() != WindowBoundary::CURRENT_ROW_RANGE ||
	    window.WindowExclude() != WindowExcludeMode::NO_OTHER) {
		throw ParserException("Only PARTITION BY is allowed in the OVER clause of %s", name);
	}
}

inline void OracleOrdering(vector<OrderByNode> &orders) {
	for (auto &order : orders) {
		if (order.null_order == OrderByNullType::ORDER_DEFAULT) {
			order.null_order =
			    order.type == OrderType::DESCENDING ? OrderByNullType::NULLS_FIRST : OrderByNullType::NULLS_LAST;
		}
	}
}

// Keep the rank key separate from the measure. A NULL measure can still win the rank.
inline void TransformKeep(string &name, vector<FunctionArgument> &args, vector<OrderByNode> &orders) {
	if (args.size() != 1 || args[0].HasName() || orders.empty()) {
		throw ParserException("Oracle KEEP requires a single measure and ORDER BY");
	}
	const bool last = StringUtil::StartsWith(name, "__ora_keep_last_");
	auto aggregate = name.substr(strlen(last ? "__ora_keep_last_" : "__ora_keep_first_"));
	OracleOrdering(orders);
	vector<unique_ptr<ParsedExpression>> keys;
	for (auto &order : orders) {
		// Use the smallest binary key in either direction. Reversing a sort also reverses NULL placement.
		const bool desc = (order.type == OrderType::DESCENDING) != last;
		const bool first = (order.null_order == OrderByNullType::NULLS_FIRST) != last;
		keys.push_back(std::move(order.expression));
		keys.push_back(
		    ConstantExpression::String(string(desc ? "desc" : "asc") + (first ? " nulls first" : " nulls last")));
	}
	orders.clear();
	auto &measure = args[0].GetExpressionMutable();
	if (aggregate == "min" || aggregate == "max") {
		// Resolve ties using the measure itself, after all rank keys. arg_min_null
		// preserves all-NULL winning groups without falling through to the next rank.
		keys.push_back(measure->Copy());
		keys.push_back(ConstantExpression::String(aggregate == "min" ? "asc nulls last" : "desc nulls last"));
		name = "arg_min_null";
	} else {
		if (aggregate == "count") {
			if (measure->GetExpressionType() == ExpressionType::STAR &&
			    !measure->Cast<StarExpression>().RelationName().IsSet()) {
				measure = ConstantExpression::Boolean(true);
			} else {
				measure = make_uniq<OperatorExpression>(ExpressionType::OPERATOR_IS_NOT_NULL, std::move(measure));
			}
		}
		name = "__ora_keep_" + aggregate;
	}
	args.emplace_back(make_uniq<FunctionExpression>(Identifier("create_sort_key"), std::move(keys)));
}

inline unique_ptr<ParsedExpression> ReportRatio(unique_ptr<WindowExpression> window) {
	PartitionOnly(*window, "RATIO_TO_REPORT");
	if (window->GetArguments().size() != 1 || window->GetArguments()[0].HasName() || window->Distinct() ||
	    window->Filter() || !window->ArgOrders().empty() || window->HasIgnoreNulls()) {
		throw ParserException("RATIO_TO_REPORT requires a single expression and OVER");
	}
	window->SetFunctionName("sum");
	vector<unique_ptr<ParsedExpression>> args;
	args.push_back(window->GetArguments()[0].GetExpression().Copy());
	args.push_back(std::move(window));
	return make_uniq<FunctionExpression>(Identifier("__ora_ratio"), std::move(args));
}

inline unique_ptr<ParsedExpression> RankArithmetic(const char *op, unique_ptr<ParsedExpression> left,
                                                   unique_ptr<ParsedExpression> right) {
	vector<unique_ptr<ParsedExpression>> terms;
	terms.push_back(std::move(left));
	terms.push_back(std::move(right));
	return make_uniq<FunctionExpression>(Identifier(op), std::move(terms), nullptr, nullptr, false, true);
}

// A hypothetical row only needs counts of rows preceding it. Compose a lexicographic
// predicate, preserving independent direction and NULL placement for every sort key.
inline unique_ptr<ParsedExpression> HypotheticalRank(const string &name, vector<FunctionArgument> &args,
                                                     vector<OrderByNode> &orders) {
	if (orders.empty() || args.size() != orders.size()) {
		throw ParserException("Oracle hypothetical rank needs one argument per ORDER BY expression");
	}
	OracleOrdering(orders);
	const bool dense = name == "dense_rank";
	const bool cumulative = name == "cume_dist";
	using E = ExpressionType;
	unique_ptr<ParsedExpression> before;
	for (idx_t i = orders.size(); i-- > 0;) {
		auto &key = orders[i].expression;
		auto &target = args[i].GetExpression();
		if (args[i].HasName() || !target.IsScalar()) {
			throw ParserException("Oracle hypothetical rank requires constant arguments");
		}
		const bool null_first = orders[i].null_order == OrderByNullType::NULLS_FIRST;
		auto cmp = orders[i].type == OrderType::DESCENDING ? E::COMPARE_GREATERTHAN : E::COMPARE_LESSTHAN;
		// The predicate feeds FILTER, where UNKNOWN and FALSE both exclude a row.
		// With a non-NULL target and NULLS LAST a single comparison suffices.
		unique_ptr<ParsedExpression> precedes = make_uniq<ComparisonExpression>(cmp, key->Copy(), target.Copy());
		if (null_first || target.GetExpressionClass() != ExpressionClass::CONSTANT ||
		    target.Cast<ConstantExpression>().GetLiteral().IsNull()) {
			auto null_key =
			    make_uniq<OperatorExpression>(null_first ? E::OPERATOR_IS_NULL : E::OPERATOR_IS_NOT_NULL, key->Copy());
			auto null_target = make_uniq<OperatorExpression>(null_first ? E::OPERATOR_IS_NOT_NULL : E::OPERATOR_IS_NULL,
			                                                 target.Copy());
			auto before_null =
			    make_uniq<ConjunctionExpression>(E::CONJUNCTION_AND, std::move(null_key), std::move(null_target));
			precedes = make_uniq<ConjunctionExpression>(E::CONJUNCTION_OR, std::move(precedes), std::move(before_null));
		}
		if (before || cumulative) {
			unique_ptr<ParsedExpression> equal =
			    make_uniq<ComparisonExpression>(E::COMPARE_NOT_DISTINCT_FROM, key->Copy(), target.Copy());
			if (before) {
				equal = make_uniq<ConjunctionExpression>(E::CONJUNCTION_AND, std::move(equal), std::move(before));
			}
			before = make_uniq<ConjunctionExpression>(E::CONJUNCTION_OR, std::move(precedes), std::move(equal));
		} else {
			before = std::move(precedes);
		}
	}
	vector<unique_ptr<ParsedExpression>> values;
	if (dense) {
		if (orders.size() == 1 && orders[0].null_order == OrderByNullType::NULLS_LAST) {
			values.push_back(std::move(orders[0].expression));
		} else {
			// A struct counts a NULL key as a distinct peer group.
			vector<unique_ptr<ParsedExpression>> keys;
			for (auto &order : orders) {
				keys.push_back(std::move(order.expression));
			}
			values.push_back(make_uniq<FunctionExpression>(Identifier("row"), std::move(keys)));
		}
	}
	unique_ptr<ParsedExpression> count = make_uniq<FunctionExpression>(
	    Identifier(dense ? "count" : "count_star"), std::move(values), std::move(before), nullptr, dense);
	if (name != "percent_rank") {
		count = RankArithmetic("+", std::move(count), ConstantExpression::Integer(1));
	}
	if (dense || name == "rank") {
		return count;
	}
	auto total = make_uniq<FunctionExpression>(Identifier("count_star"), vector<unique_ptr<ParsedExpression>> {});
	if (cumulative) {
		return RankArithmetic("/", std::move(count),
		                      RankArithmetic("+", std::move(total), ConstantExpression::Integer(1)));
	}
	auto result = make_uniq<CaseExpression>();
	CaseCheck empty;
	empty.when_expr = make_uniq<ComparisonExpression>(E::COMPARE_EQUAL, total->Copy(), ConstantExpression::Integer(0));
	empty.then_expr = ConstantExpression::Integer(0);
	result->CaseChecksMutable().push_back(std::move(empty));
	result->ElseMutable() = RankArithmetic("/", std::move(count), std::move(total));
	return std::move(result);
}

} // namespace oracle_compat
} // namespace duckdb
