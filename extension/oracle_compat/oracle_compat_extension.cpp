#include "duckdb/catalog/catalog.hpp"
#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/common/numeric_utils.hpp"
#include "duckdb/function/type_constructor.hpp"
#include "duckdb/main/config.hpp"
#include "duckdb/main/settings.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/window_expression.hpp"
#include "duckdb/parser/parsed_data/create_view_info.hpp"
#include "duckdb/parser/parser.hpp"
#include "duckdb/planner/planner_extension.hpp"

namespace duckdb {
void RegisterOracleAnalytics(ExtensionLoader &loader);
void RegisterOracleScalars(ExtensionLoader &loader);
void RegisterOracleRegexp(ExtensionLoader &loader);
namespace {

LogicalType BindNumber(BindLogicalTypeInput &input) {
	if (input.modifiers.empty()) {
		// Match DuckDB's default DECIMAL only when precision and scale are both omitted.
		return LogicalType::DECIMAL(18, 3);
	}
	const auto precision = input.modifiers[0].GetValue().GetValue<int64_t>();
	const auto scale = input.modifiers[1].GetValue().GetValue<int64_t>();
	if (precision < 1 || precision > Decimal::MAX_WIDTH_INT64) {
		throw BinderException(input.GetLocation(0), "NUMBER supports precision from 1 to 18");
	}
	if (scale < 0 || scale > precision) {
		throw BinderException(input.GetLocation(1), "NUMBER supports scale from 0 to the declared precision");
	}
	return LogicalType::DECIMAL(NumericCast<uint32_t>(precision), NumericCast<uint32_t>(scale));
}

void RegisterNumber(ExtensionLoader &loader) {
	TypeConstructorSet constructors(Identifier("number"));
	constructors.AddFunction(TypeConstructor(TypeConstructor::Signature(), BindNumber));

	auto signature = TypeConstructor::Signature();
	signature.AddParameter("precision", LogicalType::BIGINT);
	signature.AddParameter("scale", LogicalType::BIGINT, Value::BIGINT(0));
	constructors.AddFunction(TypeConstructor(std::move(signature), BindNumber));
	loader.RegisterType("number", LogicalTypeId::DECIMAL, std::move(constructors));
}

LogicalType BindVarchar2(BindLogicalTypeInput &input) {
	if (input.modifiers[0].GetValue().GetValue<int64_t>() < 1) {
		throw BinderException(input.GetLocation(0), "VARCHAR2 and NVARCHAR2 require a positive length");
	}
	// As with DuckDB VARCHAR(n), no length check is added to writes.
	return LogicalType::VARCHAR;
}

void RegisterVarchar2(ExtensionLoader &loader, const string &name) {
	auto signature = TypeConstructor::Signature();
	signature.AddParameter("length", LogicalType::BIGINT);
	TypeConstructorSet constructors {Identifier(name)};
	constructors.AddFunction(TypeConstructor(std::move(signature), BindVarchar2));
	loader.RegisterType(name, LogicalType::VARCHAR, std::move(constructors));
}

void RegisterDual(ExtensionLoader &loader) {
	auto &db = loader.GetDatabaseInstance();
	auto &catalog = Catalog::GetSystemCatalog(db);
	auto parser = Parser::GetBuiltinParser();
	CreateViewInfo view;
	view.SetSchema(Identifier::DefaultSchema());
	view.SetViewName(Identifier("dual"));
	view.internal = true;
	view.temporary = true;
	view.extension_name = loader.GetRegisteredExtensionName();
	view.sql = "SELECT 'X' AS dummy";
	view.query = CreateViewInfo::ParseSelect(parser, view.sql);
	catalog.CreateView(CatalogTransaction::GetSystemTransaction(db), view);
}

// The binder consults value functions only after local column and alias resolution.
GetSQLValueFunctionReturnType OracleValueFunction(PlannerExtensionInput &, const string &name,
                                                  unique_ptr<ParsedExpression> &result) {
	vector<unique_ptr<ParsedExpression>> args;
	if (StringUtil::CIEquals(name, "rownum")) {
		auto window = make_uniq<WindowExpression>("system", "main", "row_number");
		window->WindowStartMutable() = WindowBoundary::UNBOUNDED_PRECEDING;
		window->WindowEndMutable() = WindowBoundary::CURRENT_ROW_RANGE;
		result = std::move(window);
	} else if (StringUtil::CIEquals(name, "sessiontimezone")) {
		args.push_back(ConstantExpression::String("TimeZone"));
		result = make_uniq<FunctionExpression>(Identifier("current_setting"), std::move(args));
	} else if (StringUtil::CIEquals(name, "dbtimezone")) {
		result = ConstantExpression::String("+00:00");
	} else if (StringUtil::CIEquals(name, "systimestamp")) {
		result = make_uniq<FunctionExpression>(Identifier("get_current_timestamp"), std::move(args));
	} else if (StringUtil::CIEquals(name, "sysdate") || StringUtil::CIEquals(name, "current_date")) {
		vector<unique_ptr<ParsedExpression>> empty;
		args.push_back(make_uniq<FunctionExpression>(Identifier("current_localtimestamp"), std::move(empty)));
		result = make_uniq<FunctionExpression>(Identifier("__ora_date"), std::move(args));
	} else {
		return GetSQLValueFunctionReturnType::CONTINUE_BINDING;
	}
	return GetSQLValueFunctionReturnType::FINISH_BINDING;
}

void LoadOracleCompat(ExtensionLoader &loader) {
	loader.SetDescription("Oracle type names and DUAL for the Oracle SQL compatibility build");
	RegisterNumber(loader);
	RegisterVarchar2(loader, "varchar2");
	RegisterVarchar2(loader, "nvarchar2");
	loader.RegisterType("binary_float", LogicalType::FLOAT);
	loader.RegisterType("binary_double", LogicalType::DOUBLE);
	loader.RegisterType("oracle_date", LogicalType::TIMESTAMP_S);

	RegisterDual(loader);
	RegisterOracleAnalytics(loader);
	RegisterOracleRegexp(loader);
	RegisterOracleScalars(loader);
	PlannerExtension planner;
	planner.get_sql_value_function = OracleValueFunction;
	auto &config = DBConfig::GetConfig(loader.GetDatabaseInstance());
	Value current;
	if (!config.TryGetCurrentUserSetting(DefaultNullOrderSetting::SettingIndex, current)) {
		config.SetOptionByName(Identifier(DefaultNullOrderSetting::Name), Value("NULLS_LAST_ON_ASC_FIRST_ON_DESC"));
	}
	PlannerExtension::Register(config, std::move(planner));
}

} // namespace
} // namespace duckdb

extern "C" {
DUCKDB_CPP_EXTENSION_ENTRY(oracle_compat, loader) {
	duckdb::LoadOracleCompat(loader);
}
}
