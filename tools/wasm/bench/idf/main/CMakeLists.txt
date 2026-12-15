idf_component_register(SRCS "bench_main.c" "../../bench.c" "../../bench_app.c"
                       INCLUDE_DIRS "."
                       REQUIRES wamr esp_timer esp_psram
                       EMBED_FILES "../../bench.wasm" "../../bench.xtensa.aot")
set_source_files_properties("../../bench_app.c" PROPERTIES COMPILE_DEFINITIONS FIG_APP_NATIVE)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-function)
