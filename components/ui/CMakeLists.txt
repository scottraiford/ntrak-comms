# Renders a snapshot published by `station` and posts commands back to it.
# Must not depend on `mumble` - a dead server must still leave a live screen.
# The screens (ui.c, ui_*.c, gesture.c) include no ESP-IDF header and build on
# the host as the simulator (host/); only ui_port_esp.c is device code.
idf_component_register(
    SRCS "ui.c" "ui_theme.c" "ui_splash.c" "ui_ptt.c" "ui_config.c" "gesture.c" "ui_port_esp.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES contracts bsp lvgl__lvgl
    PRIV_REQUIRES esp_lcd esp_timer
    EMBED_FILES "splash_logo.bin"
)

# The lvgl component exports its root but not include/, where 9.6 keeps the
# public headers (`lvgl/lvgl.h`). Take the directory from the component
# itself rather than hardcoding managed_components/.
idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PUBLIC "${lvgl_dir}/include")
