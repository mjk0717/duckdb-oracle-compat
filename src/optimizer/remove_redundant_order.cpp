#include "duckdb/optimizer/remove_redundant_order.hpp"

#include "duckdb/planner/expression/bound_aggregate_expression.hpp"
#include "duckdb/planner/operator/logical_aggregate.hpp"
#include "duckdb/planner/operator/logical_order.hpp"
#include "duckdb/planner/operator/logical_set_operation.hpp"
#ifdef DUCKDB_ORACLE_COMPAT
#include "duckdb/planner/operator/logical_materialized_cte.hpp"
#endif

namespace duckdb {

namespace {

//! A hash aggregate sinks in parallel, so the input order never reaches its aggregates; an ungrouped aggregate sinks in
//! order when one of its aggregates reads the rows in order
bool AggregateDiscardsOrder(const LogicalAggregate &aggr) {
	if (aggr.preserve_input_order) {
		// DISTINCT ON keeps the first row of every group in input order
		return false;
	}
	if (!aggr.groups.empty()) {
		return true;
	}
	for (auto &expr : aggr.expressions) {
		auto &bound = expr->Cast<BoundAggregateExpression>();
		if (bound.GetOrderBys()) {
			// the aggregate sorts its own input
			continue;
		}
		if (bound.Function().GetOrderDependent() == AggregateOrderDependent::ORDER_DEPENDENT) {
			return false;
		}
	}
	return true;
}

//! UNION ALL concatenates its inputs in order; the hash-based set operations do not
bool SetOperationDiscardsOrder(const LogicalSetOperation &setop) {
	return setop.type != LogicalOperatorType::LOGICAL_UNION || !setop.setop_all;
}

#ifdef DUCKDB_ORACLE_COMPAT
bool OnlyColumnReferences(const vector<unique_ptr<Expression>> &expressions) {
	for (auto &expr : expressions) {
		if (expr->GetExpressionClass() != ExpressionClass::BOUND_COLUMN_REF) {
			return false;
		}
	}
	return true;
}

// A grouped aggregate can still contain first(), list(), or an ordered or volatile argument.
// Require the bound functions themselves to be insensitive to order, including for GROUP BY.
bool CanDiscardTraversalOrder(const LogicalAggregate &aggregate) {
	if (aggregate.preserve_input_order || aggregate.expressions.empty() || !OnlyColumnReferences(aggregate.groups)) {
		return false;
	}
	for (auto &expr : aggregate.expressions) {
		auto &agg = expr->Cast<BoundAggregateExpression>();
		if (agg.Function().GetOrderDependent() != AggregateOrderDependent::NOT_ORDER_DEPENDENT || agg.GetOrderBys() ||
		    agg.GetFilter() || !OnlyColumnReferences(agg.GetChildren())) {
			return false;
		}
	}
	return true;
}

// The implicit CONNECT BY sort is inside the materialized source's consumer. Do not pass the
// discarded-order flag to the producer, which assigns row numbers, or into recursive branches.
void RemoveTraversalOrder(LogicalOperator &op, const LogicalAggregate &aggregate) {
	if (op.type == LogicalOperatorType::LOGICAL_CROSS_PRODUCT) {
		for (auto &child : op.children) {
			RemoveTraversalOrder(*child, aggregate);
		}
		return;
	}
	if (op.type == LogicalOperatorType::LOGICAL_PROJECTION && OnlyColumnReferences(op.expressions)) {
		RemoveTraversalOrder(*op.children[0], aggregate);
		return;
	}
	if (op.type != LogicalOperatorType::LOGICAL_MATERIALIZED_CTE ||
	    op.Cast<LogicalMaterializedCTE>().ctename != "__ora_walk_source" || !CanDiscardTraversalOrder(aggregate)) {
		return;
	}
	auto consumer = &op.children[1];
	// The recursive CTE can still have its single-use materialization wrapper before inlining.
	if ((*consumer)->type == LogicalOperatorType::LOGICAL_MATERIALIZED_CTE &&
	    (*consumer)->Cast<LogicalMaterializedCTE>().ctename == "__ora_tree") {
		consumer = &(*consumer)->children[1];
	}
	while ((*consumer)->type == LogicalOperatorType::LOGICAL_PROJECTION &&
	       OnlyColumnReferences((*consumer)->expressions)) {
		consumer = &(*consumer)->children[0];
	}
	if ((*consumer)->type != LogicalOperatorType::LOGICAL_ORDER_BY || (*consumer)->HasProjectionMap()) {
		return;
	}
	auto &sort = (*consumer)->Cast<LogicalOrder>();
	if (sort.orders.size() == 1 &&
	    sort.orders[0].expression->GetExpressionClass() == ExpressionClass::BOUND_COLUMN_REF &&
	    sort.orders[0].expression->GetReturnType().id() == LogicalTypeId::LIST) {
		auto input = std::move(sort.children[0]);
		*consumer = std::move(input);
	}
}
#endif

} // namespace

void RemoveRedundantOrder::Optimize(unique_ptr<LogicalOperator> &op) {
	// the order of the query result is observable
	Optimize(op, false);
}

void RemoveRedundantOrder::Optimize(unique_ptr<LogicalOperator> &op, bool order_discarded) {
	switch (op->type) {
	case LogicalOperatorType::LOGICAL_ORDER_BY: {
		if (order_discarded && !op->HasProjectionMap()) {
			// nothing above reads the order: drop the sort and look at its input in the same context
			auto child = std::move(op->children[0]);
			op = std::move(child);
			Optimize(op, true);
			return;
		}
		// a sort replaces whatever order its input had
		Optimize(op->children[0], true);
		return;
	}
	case LogicalOperatorType::LOGICAL_TOP_N:
		Optimize(op->children[0], true);
		return;
	case LogicalOperatorType::LOGICAL_AGGREGATE_AND_GROUP_BY:
#ifdef DUCKDB_ORACLE_COMPAT
		RemoveTraversalOrder(*op->children[0], op->Cast<LogicalAggregate>());
#endif
		Optimize(op->children[0], AggregateDiscardsOrder(op->Cast<LogicalAggregate>()));
		return;
	case LogicalOperatorType::LOGICAL_UNION:
	case LogicalOperatorType::LOGICAL_EXCEPT:
	case LogicalOperatorType::LOGICAL_INTERSECT: {
		auto discards = order_discarded || SetOperationDiscardsOrder(op->Cast<LogicalSetOperation>());
		for (auto &child : op->children) {
			Optimize(child, discards);
		}
		return;
	}
	case LogicalOperatorType::LOGICAL_COMPARISON_JOIN:
	case LogicalOperatorType::LOGICAL_ANY_JOIN:
	case LogicalOperatorType::LOGICAL_CROSS_PRODUCT:
	case LogicalOperatorType::LOGICAL_ASOF_JOIN:
		// joins do not preserve the order of either input
		for (auto &child : op->children) {
			Optimize(child, true);
		}
		return;
	case LogicalOperatorType::LOGICAL_PROJECTION:
	case LogicalOperatorType::LOGICAL_FILTER:
	case LogicalOperatorType::LOGICAL_UNNEST:
		// row-wise operators neither read nor change the order: the operators above them decide
		Optimize(op->children[0], order_discarded);
		return;
	default:
		// everything else (LIMIT, window functions, samples, CTEs, DML sinks, ...) may read its input in order
		for (auto &child : op->children) {
			Optimize(child, false);
		}
		return;
	}
}

} // namespace duckdb
