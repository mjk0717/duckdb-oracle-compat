#include "duckdb/catalog/catalog.hpp"
#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/common/numeric_utils.hpp"
#include "duckdb/function/type_constructor.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/parser/parsed_data/create_view_info.hpp"
#include "duckdb/parser/parser.hpp"

namespace duckdb {
namespace {

LogicalType BindNumber(BindLogicalTypeInput &input) {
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
	// No zero-argument overload: unconstrained NUMBER has no fixed scale.
	auto signature = TypeConstructor::Signature();
	signature.AddParameter("precision", LogicalType::BIGINT);
	signature.AddParameter("scale", LogicalType::BIGINT, Value::BIGINT(0));
	TypeConstructorSet constructors(Identifier("number"));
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

void LoadOracleCompat(ExtensionLoader &loader) {
	loader.SetDescription("Oracle type names and DUAL for the Oracle SQL compatibility build");
	RegisterNumber(loader);
	RegisterVarchar2(loader, "varchar2");
	RegisterVarchar2(loader, "nvarchar2");
	loader.RegisterType("binary_float", LogicalType::FLOAT);
	loader.RegisterType("binary_double", LogicalType::DOUBLE);

	RegisterDual(loader);
}

} // namespace
} // namespace duckdb

extern "C" {
DUCKDB_CPP_EXTENSION_ENTRY(oracle_compat, loader) {
	duckdb::LoadOracleCompat(loader);
}
}
