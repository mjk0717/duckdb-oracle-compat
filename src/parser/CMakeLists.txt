add_subdirectory(constraints)
add_subdirectory(expression)
add_subdirectory(parsed_data)
add_subdirectory(peg)
add_subdirectory(query_node)
add_subdirectory(statement)
add_subdirectory(tableref)

add_library_unity(
  duckdb_parser
  OBJECT
  base_expression.cpp
  catalog_name_stripper.cpp
  common_table_expression_info.cpp
  column_definition.cpp
  column_list.cpp
  constraint.cpp
  expression_util.cpp
  keyword_helper.cpp
  literal.cpp
  parsed_expression.cpp
  parsed_expression_iterator.cpp
  parser.cpp
  qualified_name.cpp
  query_error_context.cpp
  query_node.cpp
  result_modifier.cpp
  token_iterator.cpp
  tableref.cpp)
if(DUCKDB_EXTENSION_ORACLE_COMPAT_SHOULD_LINK)
  target_compile_definitions(duckdb_parser PRIVATE DUCKDB_ORACLE_COMPAT)
  target_sources(duckdb_parser PRIVATE oracle_query.cpp oracle_join.cpp
                                       oracle_hierarchy.cpp)
endif()
set(ALL_OBJECT_FILES
    ${ALL_OBJECT_FILES} $<TARGET_OBJECTS:duckdb_parser>
    PARENT_SCOPE)
