# Types and handles only. Depends on nothing but FreeRTOS, and must stay that
# way - this component exists to keep the dependency graph acyclic.
idf_component_register(
    INCLUDE_DIRS "include"
    REQUIRES freertos
)
