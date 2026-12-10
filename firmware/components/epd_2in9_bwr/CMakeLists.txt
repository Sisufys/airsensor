# WeAct / GDEM029C90 2.9" black-white-red e-paper (SSD1680): full BWR and fast B/W partial refresh
idf_component_register(SRCS "epd_2in9_bwr.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_spi esp_driver_gpio
                       PRIV_REQUIRES esp_timer)
