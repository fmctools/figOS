# Sample UI (id playground): an app on figOS's API (figos.h) and nothing else.
idf_component_register(SRCS "playground.c" "playground_icon.c" INCLUDE_DIRS "." REQUIRES figos)
