# Sensirion SCD30 (CO2, temperature, humidity) and SPS30 (particulate matter) I2C drivers
idf_component_register(SRCS "sensirion_i2c.c" "scd30.c" "sps30.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "."
                       REQUIRES esp_driver_i2c esp_driver_gpio)
