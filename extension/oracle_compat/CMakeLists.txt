project(OracleCompatExtension)

build_extension_library(oracle_compat NO_LOADABLE oracle_compat_extension.cpp)

install(
  TARGETS oracle_compat_extension
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")
