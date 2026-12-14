# Opt in through DUCKDB_EXTENSION_CONFIGS to build the compatibility shell and its tests.
duckdb_extension_load(oracle_compat LOAD_TESTS)
duckdb_extension_statically_link(oracle_compat)
