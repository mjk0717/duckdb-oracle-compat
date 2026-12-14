project(OracleCompatExtension)

build_extension_library(oracle_compat NO_LOADABLE oracle_compat_extension.cpp oracle_analytics.cpp oracle_regexp.cpp oracle_scalars.cpp)
target_include_directories(oracle_compat_extension PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../core_functions/include)

install(
  TARGETS oracle_compat_extension
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")
