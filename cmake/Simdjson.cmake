# Keep the parser private to PHPX. Static SDK consumers also get its object
# inside libphpx.a and need no extra include paths or linker flags.
option(PHPX_WITH_SIMDJSON "Decode JSON using the bundled simdjson" ON)
if(PHPX_WITH_SIMDJSON AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT PHPX_NANO)
    get_filename_component(_phpx_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
    set(_simdjson "${_phpx_root}/thirdparty/simdjson")
    add_library(phpx_simdjson OBJECT "${_simdjson}/src/simdjson.cpp")
    set_target_properties(phpx_simdjson PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_include_directories(phpx_simdjson PRIVATE "${_simdjson}/include" "${_simdjson}/src")
    target_compile_definitions(phpx_simdjson PRIVATE SIMDJSON_EXCEPTIONS=0)
    target_sources(phpx PRIVATE $<TARGET_OBJECTS:phpx_simdjson>)
    target_include_directories(phpx PRIVATE "${_simdjson}/include")
    set_property(SOURCE "${_phpx_root}/src/std/json.cc" APPEND PROPERTY
        COMPILE_DEFINITIONS PHPX_HAVE_SIMDJSON=1 SIMDJSON_EXCEPTIONS=0)
    if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        set_property(SOURCE "${_phpx_root}/src/std/json.cc" APPEND PROPERTY
            COMPILE_OPTIONS -fvisibility-inlines-hidden)
    endif()
endif()
