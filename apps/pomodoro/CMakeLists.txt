# Pomodoro: an app on figOS's API (sys/figos.h) and nothing else.
idf_component_register(SRCS "pomodoro.c" "pomodoro_icon.c" INCLUDE_DIRS "." REQUIRES figos)
