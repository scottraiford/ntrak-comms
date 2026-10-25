# libopus 1.6.1 from the submodule (components/opus/opus), built from source:
# fixed-point, no float API, no DNN features, no SIMD (the S3 has none the
# code knows). From source rather than Espressif's binary esp_audio_codec so
# that codec state can be placed in internal RAM (opus_*_get_size + _init)
# and so `make host-test` exercises exactly the code the device runs.
# Compiled at -O2 regardless of the project's optimisation level: IDF's
# default -Og would make the codec several times slower.
set(OPUS_DIR ${CMAKE_CURRENT_LIST_DIR}/opus)
if(NOT EXISTS ${OPUS_DIR}/include/opus.h)
    message(FATAL_ERROR "libopus submodule missing: git submodule update --init")
endif()

file(GLOB CELT_SRCS ${OPUS_DIR}/celt/*.c)
file(GLOB SILK_SRCS ${OPUS_DIR}/silk/*.c ${OPUS_DIR}/silk/fixed/*.c)
file(GLOB OPUS_SRCS ${OPUS_DIR}/src/*.c)
list(FILTER CELT_SRCS EXCLUDE REGEX "(_demo|mini_kfft)\\.c$")
list(FILTER OPUS_SRCS EXCLUDE REGEX "(_demo|opus_compare|qext_compare|analysis|mlp|mlp_data)\\.c$")   # demos and the float-only analysis

idf_component_register(
    SRCS ${CELT_SRCS} ${SILK_SRCS} ${OPUS_SRCS}
    INCLUDE_DIRS ${OPUS_DIR}/include
    PRIV_INCLUDE_DIRS ${OPUS_DIR} ${OPUS_DIR}/celt ${OPUS_DIR}/silk ${OPUS_DIR}/silk/fixed ${OPUS_DIR}/src
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    OPUS_BUILD FIXED_POINT=1 DISABLE_FLOAT_API VAR_ARRAYS HAVE_LRINT HAVE_LRINTF PACKAGE_VERSION="1.6.1")
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -w -Wno-error)
