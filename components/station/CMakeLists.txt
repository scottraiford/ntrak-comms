# The coordinator, and the only component that knows the others exist.
# If `main` grows a decision, it belongs here instead.
idf_component_register(
    SRCS "station.c"
    INCLUDE_DIRS "include"
    REQUIRES contracts audio mumble ui nvs_flash
)
