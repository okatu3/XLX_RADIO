# ESP-IDF component around mbelib-neo (GPL-2.0-or-later): vendor/mbelib-neo is the unmodified release source
# archive (mbelib-neo-2.6.15-source.tar.gz, SHA-256 49cb50ce9356d6e81be15c694b167c4db2570cd623faf0cd8a51f2d478a66da6,
# tag v2.6.15 = commit ee5c8c3434079a4d8c892751b6ac18758df09eb5). Nothing in it is changed; what the ESP32 needs
# differently is set here with compiler options. A newer release: unpack it over vendor/mbelib-neo.
set(MBELIB_ROOT "${CMAKE_CURRENT_LIST_DIR}/vendor/mbelib-neo")
set(MBELIB_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
# PFFFT (pffft-neo since 2.6.9) comes inside the release as a pinned archive; it is unpacked into a build
# directory named after the archive, so a build directory made with an older release never reuses its FFT.
file(GLOB _pffft_tgz "${MBELIB_ROOT}/third_party/pffft-*.tar.gz")
list(LENGTH _pffft_tgz _pffft_n)
if(NOT _pffft_n EQUAL 1)
    message(FATAL_ERROR "expected one PFFFT archive in ${MBELIB_ROOT}/third_party, found: ${_pffft_tgz}")
endif()
get_filename_component(_pffft_name "${_pffft_tgz}" NAME_WE)
set(PFFFT_DIR "${CMAKE_CURRENT_BINARY_DIR}/${_pffft_name}")

# first-party sources without the x86 AVX2 kernels and the TETRA codec
file(GLOB MBELIB_SOURCES "${MBELIB_ROOT}/src/ambe/*.c" "${MBELIB_ROOT}/src/core/*.c" "${MBELIB_ROOT}/src/ecc/*.c"
                         "${MBELIB_ROOT}/src/imbe/*.c")
list(FILTER MBELIB_SOURCES EXCLUDE REGEX "_avx2\\.c$")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # unpack PFFFT into the build directory
    if(NOT EXISTS "${PFFFT_DIR}/src/pffft.c")
        file(MAKE_DIRECTORY "${PFFFT_DIR}")
        execute_process(COMMAND ${CMAKE_COMMAND} -E tar xzf "${_pffft_tgz}" WORKING_DIRECTORY "${PFFFT_DIR}"
                        RESULT_VARIABLE _rc)
        file(GLOB _top "${PFFFT_DIR}/pffft-*")
        if(_rc OR NOT _top)
            message(FATAL_ERROR "cannot unpack ${_pffft_tgz}")
        endif()
        file(GLOB _items "${_top}/*")
        foreach(_i ${_items})
            get_filename_component(_n "${_i}" NAME)
            file(RENAME "${_i}" "${PFFFT_DIR}/${_n}")
        endforeach()
    endif()
    # <mbelib-neo/version.h>, which upstream generates at CMake time
    file(READ "${MBELIB_ROOT}/CMakeLists.txt" _top_cmake)
    if(NOT _top_cmake MATCHES "project\\(mbelib-neo[^)]*VERSION[ \t\r\n]+([0-9]+\\.[0-9]+\\.[0-9]+)")
        message(FATAL_ERROR "mbelib-neo version not found in ${MBELIB_ROOT}/CMakeLists.txt")
    endif()
    set(PROJECT_VERSION "${CMAKE_MATCH_1}")
    configure_file("${MBELIB_ROOT}/include/mbelib-neo/version.h.in" "${MBELIB_GEN_DIR}/mbelib-neo/version.h" @ONLY)
endif()

idf_component_register(
    SRCS ${MBELIB_SOURCES} "${PFFFT_DIR}/src/pffft.c" "${PFFFT_DIR}/src/pffft_common.c"
    INCLUDE_DIRS "${MBELIB_ROOT}/include" "${MBELIB_GEN_DIR}"
    PRIV_INCLUDE_DIRS "${MBELIB_ROOT}/src" "${MBELIB_ROOT}/src/internal" "${PFFFT_DIR}/include/pffft"
)

# Static library, scalar FFT (no SIMD on Xtensa).
target_compile_definitions(${COMPONENT_LIB} PUBLIC MBE_STATIC=1 PRIVATE MBE_BUILDING=1 PFFFT_STATIC_DEFINE PFFFT_SIMD_DISABLE=1)
# No thread-local storage: ESP-IDF reserves the whole TLS block (tens of KB of mbelib's DCT caches) inside
# EVERY task's stack, so even the 1 KB IPC task cannot be created and the chip reboots at start-up. The codec
# is used from one task only, so plain statics do. mbelib-neo writes "__thread" (mbe_compiler.h); defining it
# away here leaves the vendor source untouched.
target_compile_definitions(${COMPONENT_LIB} PRIVATE "__thread=")
target_compile_options(${COMPONENT_LIB} PRIVATE -w)
# Tone detection (encoder, every frame) in single precision: see mbe_f32.h. Both files share the
# mbe_tone_fit() interface, so they are built the same way.
set_source_files_properties("${MBELIB_ROOT}/src/core/mbe_tone_detect.c" "${MBELIB_ROOT}/src/core/mbe_tone_fit.c"
    PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_LIST_DIR}/mbe_f32.h;-fsingle-precision-constant")
