#include "duckdb/parser/expression/parameter_expression.hpp"
#include "duckdb/planner/binder.hpp"
#include "duckdb/planner/expression/bound_cast_expression.hpp"
#include "duckdb/planner/expression/bound_constant_expression.hpp"
#include "duckdb/planner/expression/bound_parameter_expression.hpp"
#include "duckdb/planner/expression_binder.hpp"
#include "duckdb/main/client_config.hpp"
#include "duckdb/main/prepared_statement.hpp"

namespace duckdb {

BindResult ExpressionBinder::BindExpression(ParameterExpression &expr, idx_t depth) {
	auto parameters = binder.GetParameters();
	auto parameter_id = expr.Identifier();

	if (parameters) {
		// Check if a parameter value has already been supplied (named params take precedence)
		auto &parameter_data = parameters->GetParameterData();
		auto param_data_it = parameter_data.find(parameter_id);
		if (param_data_it != parameter_data.end()) {
			// it has! emit a constant directly
			auto &data = param_data_it->second;
#ifdef DUCKDB_ORACLE_COMPAT
			// A supplied value can also be bound directly into a newly planned statement.
			const auto &value = data.GetValue();
			if (value.type().id() == LogicalTypeId::VARCHAR && !value.IsNull() && StringValue::Get(value).empty()) {
				return BindResult(make_uniq<BoundConstantExpression>(Value(), expr.GetAlias()));
			}
#endif
			auto return_type = parameters->GetReturnType(parameter_id);
			bool is_literal =
			    return_type.id() == LogicalTypeId::INTEGER_LITERAL || return_type.id() == LogicalTypeId::STRING_LITERAL;
			auto constant = make_uniq<BoundConstantExpression>(data.GetValue(), expr.GetAlias());
			if (is_literal) {
				return BindResult(std::move(constant));
			}
			auto cast = BoundCastExpression::AddCastToType(context, std::move(constant), return_type);
			return BindResult(std::move(cast));
		}
	}
	// No explicit parameter value supplied; fall back to a user variable of the same name.
	if (binder.GetBindingMode() != BindingMode::PREPARE &&
	    PreparedStatement::AllowsUserVariableFallback(parameter_id)) {
		Value variable_value;
		if (ClientConfig::GetConfig(context).GetUserVariable(parameter_id, variable_value)) {
#ifdef DUCKDB_ORACLE_COMPAT
			if (variable_value.type().id() == LogicalTypeId::VARCHAR && !variable_value.IsNull() &&
			    StringValue::Get(variable_value).empty()) {
				variable_value = Value();
			}
#endif
			auto constant = make_uniq<BoundConstantExpression>(std::move(variable_value), expr.GetAlias());
			return BindResult(std::move(constant));
		}
	}
	if (!parameters) {
		throw BinderException("Unexpected prepared parameter. This type of statement can't be prepared!");
	}

	auto bound_parameter = parameters->BindParameterExpression(expr);
	return BindResult(std::move(bound_parameter));
}

} // namespace duckdb
