#include "oracle_rownum.hpp"

#include "duckdb/common/limits.hpp"
#include "duckdb/parser/expression/case_expression.hpp"
#include "duckdb/parser/expression/columnref_expression.hpp"
#include "duckdb/parser/expression/comparison_expression.hpp"
#include "duckdb/parser/expression/conjunction_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/expression/operator_expression.hpp"

namespace duckdb {
namespace oracle_compat {
namespace {

unique_ptr<ParsedExpression> Call(const string &name, unique_ptr<ParsedExpression> first,
                                  unique_ptr<ParsedExpression> second = nullptr) {
	vector<unique_ptr<ParsedExpression>> args;
	args.push_back(std::move(first));
	if (second) {
		args.push_back(std::move(second));
	}
	return make_uniq<FunctionExpression>(Identifier(name), std::move(args));
}

unique_ptr<ParsedExpression> RowNumBound(const ParsedExpression &expr, BindContext &context,
                                         const identifier_map_t<idx_t> &aliases) {
	if (expr.GetExpressionClass() != ExpressionClass::COMPARISON) {
		return nullptr;
	}
	auto &test = expr.Cast<ComparisonExpression>();
	auto type = test.GetExpressionType();
	const bool flip = test.Left().GetExpressionClass() != ExpressionClass::COLUMN_REF;
	auto &left = flip ? test.Right() : test.Left();
	auto &right = flip ? test.Left() : test.Right();
	if (left.GetExpressionClass() != ExpressionClass::COLUMN_REF ||
	    (right.GetExpressionClass() != ExpressionClass::CONSTANT &&
	     right.GetExpressionClass() != ExpressionClass::PARAMETER)) {
		return nullptr;
	}
	auto &col = left.Cast<ColumnRefExpression>();
	if (col.IsQualified() || col.GetColumnName() != "rownum" || aliases.count(col.GetColumnName()) ||
	    context.GetMatchingBinding(col.GetColumnName())) {
		return nullptr;
	}
	if (flip) {
		type = FlipComparisonExpression(type);
	}
	// An unknown upper bound rejects the first row. LIMIT NULL would instead remove the bound.
	auto bound_value = [&]() {
		auto value = make_uniq<OperatorExpression>(ExpressionType::OPERATOR_COALESCE);
		value->GetChildrenMutable().push_back(right.Copy());
		value->GetChildrenMutable().push_back(ConstantExpression::Integer(0));
		return value;
	};
	if (type == ExpressionType::COMPARE_LESSTHANOREQUALTO) {
		return Call("greatest", ConstantExpression::Integer(0), Call("floor", bound_value()));
	}
	if (type == ExpressionType::COMPARE_LESSTHAN) {
		auto last = Call("greatest", ConstantExpression::Integer(1), Call("ceil", bound_value()));
		return Call("-", std::move(last), ConstantExpression::Integer(1));
	}
	if (type == ExpressionType::COMPARE_EQUAL || type == ExpressionType::COMPARE_GREATERTHAN ||
	    type == ExpressionType::COMPARE_GREATERTHANOREQUALTO) {
		// If row one fails the test there is no second row.
		auto bound = make_uniq<CaseExpression>();
		CaseCheck check;
		check.when_expr = make_uniq<ComparisonExpression>(type, ConstantExpression::Integer(1), right.Copy());
		const auto max_rows = type == ExpressionType::COMPARE_EQUAL ? 1 : NumericLimits<int64_t>::Maximum();
		check.then_expr = ConstantExpression::Integer(max_rows);
		bound->CaseChecksMutable().push_back(std::move(check));
		bound->ElseMutable() = ConstantExpression::Integer(0);
		return std::move(bound);
	}
	return nullptr;
}

} // namespace

// Restrict the input after other filters and before grouping, projection and ORDER BY.
// Never pull a limit from an OR, a subquery or a predicate referencing a real ROWNUM column.
unique_ptr<ParsedExpression> ExtractRowNum(unique_ptr<ParsedExpression> &where, BindContext &context,
                                           const identifier_map_t<idx_t> &aliases) {
	if (!where) {
		return nullptr;
	}
	if (where->GetExpressionType() != ExpressionType::CONJUNCTION_AND) {
		auto limit = RowNumBound(*where, context, aliases);
		if (limit) {
			where.reset();
		}
		return limit;
	}
	auto &terms = where->Cast<ConjunctionExpression>().GetChildrenMutable();
	unique_ptr<ParsedExpression> bound;
	for (idx_t i = 0; i < terms.size();) {
		auto next = RowNumBound(*terms[i], context, aliases);
		if (!next) {
			i++;
			continue;
		}
		bound = bound ? Call("least", std::move(bound), std::move(next)) : std::move(next);
		terms.erase(terms.begin() + i);
	}
	if (bound) {
		if (terms.empty()) {
			where.reset();
		} else if (terms.size() == 1) {
			auto last = std::move(terms.front());
			where = std::move(last);
		}
	}
	return bound;
}

} // namespace oracle_compat
} // namespace duckdb
