# Renders a snapshot published by `station` and posts intents back to it.
# Must not depend on `mumble` - a dead server must still leave a live screen.
idf_component_register(
    SRCS "ui.c"
    INCLUDE_DIRS "include"
    REQUIRES contracts bsp
)
