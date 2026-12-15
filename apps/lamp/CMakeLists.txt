# Lamp: an app on figOS's API (figos.h) and nothing else.
idf_component_register(SRCS "lamp.c" "lamp_icon.c" INCLUDE_DIRS "." REQUIRES figos)
