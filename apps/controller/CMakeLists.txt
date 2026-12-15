# Controller: an app on figOS's API (sys/figos.h, sys/fig_link.h) and nothing else.
idf_component_register(SRCS "controller.c" "controller_icon.c" INCLUDE_DIRS "." REQUIRES figos)
