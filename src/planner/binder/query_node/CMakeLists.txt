add_library_unity(
  duckdb_bind_query_node
  OBJECT
  bind_select_node.cpp
  bind_setop_node.cpp
  bind_recursive_cte_node.cpp
  bind_cte_node.cpp
  bind_statement_node.cpp
  bind_table_macro_node.cpp
  bind_trigger_expansion.cpp
  plan_query_node.cpp
  plan_select_node.cpp
  plan_setop.cpp
  plan_subquery.cpp)
if(DUCKDB_EXTENSION_ORACLE_COMPAT_SHOULD_LINK)
  target_compile_definitions(duckdb_bind_query_node PRIVATE DUCKDB_ORACLE_COMPAT)
  target_sources(duckdb_bind_query_node PRIVATE oracle_rownum.cpp)
endif()
set(ALL_OBJECT_FILES
    ${ALL_OBJECT_FILES} $<TARGET_OBJECTS:duckdb_bind_query_node>
    PARENT_SCOPE)
