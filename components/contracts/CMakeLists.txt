# Types, handles, and the one field accessor every writer of station_config_t
# shares. Depends on nothing but FreeRTOS, and must stay that way - this
# component exists to keep the dependency graph acyclic.
idf_component_register(
    SRCS "station_config.c" "station_schema.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos
)
