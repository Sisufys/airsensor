# Drawing primitives (rotation, dark mode) and 1-bit bitmap fonts (fonts.c: tools/gen_fonts.py)
idf_component_register(SRCS "gfx.c" "fonts.c"
                       INCLUDE_DIRS "include"
                       REQUIRES epd_2in9_bwr)
