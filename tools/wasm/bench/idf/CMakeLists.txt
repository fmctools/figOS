# The WAMR benchmark on the ESP32-S3 (design/os/installable-apps.md): FIG_WASM_MODE=fast|classic|aot idf.py -B build-MODE build,
# then run it in QEMU (qemu.sh) or on a board.
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../../../../components/wamr)
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(wamr-bench)
