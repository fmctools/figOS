# Notes: an app on figOS's API (sys/figos.h, sys/fig_link.h, sys/fig_perm.h) and nothing else.
idf_component_register(SRCS "notes.c" "adpcm.c" "notes_icon.c" INCLUDE_DIRS "." REQUIRES figos)
