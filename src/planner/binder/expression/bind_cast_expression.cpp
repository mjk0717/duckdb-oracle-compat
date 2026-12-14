#include "duckdb/parser/expression/cast_expression.hpp"
#include "duckdb/planner/expression/bound_cast_expression.hpp"
#include "duckdb/planner/expression/bound_parameter_expression.hpp"
#include "duckdb/planner/expression_binder.hpp"
#include "duckdb/planner/binder.hpp"
#ifdef DUCKDB_ORACLE_COMPAT
#include "duckdb/catalog/catalog.hpp"
#include "duckdb/catalog/entry_lookup_info.hpp"
#endif

namespace duckdb {

static LogicalType BindCastTarget(Binder &binder, const TypeExpression &target) {
#ifdef DUCKDB_ORACLE_COMPAT
	// Only casts allow an omitted VARCHAR2 length. Keep column declarations, qualified names
	// and user-defined types on the usual type constructor path.
	if (target.GetChildren().empty() && target.GetQualifiedName().Path().size() == 1 &&
	    target.GetTypeName() == "varchar2") {
		auto entry = binder.EntryRetriever().GetEntry(
		    EntryLookupInfo(CatalogType::TYPE_ENTRY, target.GetQualifiedName()), OnEntryNotFound::RETURN_NULL);
		if (entry && entry->ParentCatalog().IsSystemCatalog()) {
			return LogicalType::VARCHAR;
		}
	}
#endif
	return binder.BindLogicalType(target);
}

BindResult ExpressionBinder::BindExpression(CastExpression &expr, idx_t depth) {
	// first try to bind the child of the cast expression
	auto result = Bind(expr.ChildMutable(), depth);
	if (result.HasError()) {
		return result;
	}
	auto target_type = BindCastTarget(binder, expr.TargetType());
	// the children have been successfully resolved
	auto child = std::move(result.expression);
	if (expr.IsTryCast()) {
		if (ExpressionBinder::GetExpressionReturnType(*child) == target_type) {
			// no cast required: type matches
			return BindResult(std::move(child));
		}
		child = BoundCastExpression::AddCastToType(context, std::move(child), target_type, true);
	} else {
		// otherwise add a cast to the target type
		child = BoundCastExpression::AddCastToType(context, std::move(child), target_type);
	}
	return BindResult(std::move(child));
}
} // namespace duckdb
