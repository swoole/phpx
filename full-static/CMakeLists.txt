# PHPX 全静态构建（libphpx.a）
#
# 独立于主 CMakeLists.txt，参照 wasm/ 的模式。
# 只编译 src/core + src/std + src/typephp，与主构建使用相同的源码集合。
#
# 依赖（gmp/gmpxx/mpfr）作为 PRIVATE 链接，其符号由最终链接的自包含
# libphp.a 提供，不作为 PUBLIC 传播，避免解析到系统的 glibc 版本。
#
# 用法（由 sdk/build-native.sh 调用）：
#   cmake -S full-static -B build/full-static \
#       -DPHPX_PHP_INCLUDE_DIR=/path/to/php-src \
#       -DPHPX_GMP_INCLUDE_DIR=... -DPHPX_GMP_LIB_DIR=... \
#       -DPHPX_MPFR_INCLUDE_DIR=... -DPHPX_MPFR_LIB_DIR=...

cmake_minimum_required(VERSION 3.20)
project(phpx_full_static LANGUAGES C CXX)

set(PHPX_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")

# ---- 外部依赖路径（由调用方传入）----
set(PHPX_PHP_INCLUDE_DIR "" CACHE PATH "PHP source include root (e.g. /work)")
set(PHPX_GMP_INCLUDE_DIR "" CACHE PATH "GMP include dir")
set(PHPX_GMP_LIB_DIR "" CACHE PATH "GMP lib dir")
set(PHPX_MPFR_INCLUDE_DIR "" CACHE PATH "MPFR include dir")
set(PHPX_MPFR_LIB_DIR "" CACHE PATH "MPFR lib dir")

foreach(required_file
    "${PHPX_PHP_INCLUDE_DIR}/main/php.h"
    "${PHPX_PHP_INCLUDE_DIR}/Zend/zend.h"
    "${PHPX_GMP_INCLUDE_DIR}/gmp.h"
    "${PHPX_GMP_INCLUDE_DIR}/gmpxx.h"
    "${PHPX_MPFR_INCLUDE_DIR}/mpfr.h"
)
    if(NOT EXISTS "${required_file}")
        message(FATAL_ERROR "required header is missing: ${required_file}")
    endif()
endforeach()

# ---- wren_gc（OBJECT library，对象最终并入 phpx）----
add_library(wren_gc_obj OBJECT "${PHPX_ROOT}/thirdparty/wren-gc/src/wren_gc.c")
target_include_directories(wren_gc_obj PUBLIC "${PHPX_ROOT}/thirdparty/wren-gc/include")
set_target_properties(wren_gc_obj PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)

# ---- mpdecimal（OBJECT library，对象最终并入 phpx）----
set(MPDECIMAL_DIR "${PHPX_ROOT}/thirdparty/mpdecimal")
file(GLOB MPDEC_C_SOURCES "${MPDECIMAL_DIR}/libmpdec/*.c")
list(FILTER MPDEC_C_SOURCES EXCLUDE REGEX "bench")

add_library(mpdecimal_obj OBJECT
    ${MPDEC_C_SOURCES}
    "${MPDECIMAL_DIR}/libmpdec++/decimal.cc"
)
target_include_directories(mpdecimal_obj PUBLIC
    "${MPDECIMAL_DIR}/libmpdec"
    "${MPDECIMAL_DIR}/libmpdec++"
)
target_compile_definitions(mpdecimal_obj PRIVATE CONFIG_64 ANSI HAVE_UINT128_T)
set_target_properties(mpdecimal_obj PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(mpdecimal_obj PRIVATE -fPIC)

# ---- phpx：core + std + typephp ----
file(GLOB PHPX_CORE_SOURCES "${PHPX_ROOT}/src/core/*.cc")
file(GLOB PHPX_STD_SOURCES "${PHPX_ROOT}/src/std/*.cc")
file(GLOB PHPX_TYPEPHP_SOURCES "${PHPX_ROOT}/src/typephp/*.cc")
list(FILTER PHPX_CORE_SOURCES EXCLUDE REGEX "/[^/]+_nano\\.cc$")
list(FILTER PHPX_TYPEPHP_SOURCES EXCLUDE REGEX "/[^/]+_nano\\.cc$")

add_library(phpx STATIC
    ${PHPX_CORE_SOURCES}
    ${PHPX_STD_SOURCES}
    ${PHPX_TYPEPHP_SOURCES}
    $<TARGET_OBJECTS:mpdecimal_obj>
    $<TARGET_OBJECTS:wren_gc_obj>
)
include("${PHPX_ROOT}/cmake/Simdjson.cmake")
set_target_properties(phpx PROPERTIES
    OUTPUT_NAME phpx
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)

target_include_directories(phpx PRIVATE
    "${PHPX_ROOT}/include"
    "${PHPX_ROOT}/src/misc"
    "${PHPX_PHP_INCLUDE_DIR}"
    "${PHPX_PHP_INCLUDE_DIR}/main"
    "${PHPX_PHP_INCLUDE_DIR}/Zend"
    "${PHPX_PHP_INCLUDE_DIR}/TSRM"
    "${PHPX_PHP_INCLUDE_DIR}/ext"
    "${PHPX_PHP_INCLUDE_DIR}/ext/date/lib"
    "${PHPX_GMP_INCLUDE_DIR}"
    "${PHPX_MPFR_INCLUDE_DIR}"
    "${MPDECIMAL_DIR}/libmpdec"
    "${MPDECIMAL_DIR}/libmpdec++"
    "${PHPX_ROOT}/thirdparty/wren-gc/include"
)
target_compile_options(phpx PRIVATE -fPIC)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    target_compile_definitions(phpx PRIVATE PHPX_IOS=1)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Android")
    target_compile_definitions(phpx PRIVATE PHPX_ANDROID=1)
endif()

# gmp/gmpxx/mpfr 符号由最终链接的自包含 libphp.a 提供，用 PRIVATE 不传播；
# mpdecimal / wren_gc 已通过 OBJECT 并入本库，无需再作为依赖链接。
target_link_directories(phpx PRIVATE "${PHPX_GMP_LIB_DIR}" "${PHPX_MPFR_LIB_DIR}")
target_link_libraries(phpx PRIVATE gmp gmpxx mpfr)

install(TARGETS phpx ARCHIVE DESTINATION lib)
