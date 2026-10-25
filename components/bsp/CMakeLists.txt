# The only component that knows this is a CoreS3. Everything above it should
# survive the next change of target hardware - there have already been two.
idf_component_register(
    SRCS "bsp_cores3.c"
    INCLUDE_DIRS "include"
    REQUIRES contracts esp_lcd
    PRIV_REQUIRES esp_driver_i2c esp_driver_spi esp_driver_i2s esp_driver_gpio
)
