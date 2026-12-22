cmake_minimum_required(VERSION 3.16)
project(mapassist LANGUAGES C CXX)

add_library(mapassist SHARED src/mapassist.cpp src/layout_locator.cpp src/player_state.cpp
            src/minimap_relation.cpp)
target_include_directories(mapassist PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(mapassist PRIVATE cxx_std_17)
target_compile_options(mapassist PRIVATE -Wall -Wextra -Wpedantic)

# Pin upstream Lua 5.4.7 for the pure sandboxed pack rule runtime.
# Only core VM + safe math/string/table/utf8/base C sources are compiled;
# io/os/package/debug/coroutine C files are physically excluded at build time.
set(SF_LUA_VERSION 5.4.7)
set(SF_LUA_SHA256 9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30)
set(SF_LUA_CACHE "${CMAKE_BINARY_DIR}/lua-${SF_LUA_VERSION}")
set(SF_LUA_ARCHIVE "${SF_LUA_CACHE}/lua-${SF_LUA_VERSION}.tar.gz")
set(SF_LUA_ROOT "${SF_LUA_CACHE}/lua-${SF_LUA_VERSION}")
file(MAKE_DIRECTORY "${SF_LUA_CACHE}")

if(EXISTS "${SF_LUA_ARCHIVE}")
    file(SHA256 "${SF_LUA_ARCHIVE}" SF_LUA_CACHED_SHA256)
    if(NOT SF_LUA_CACHED_SHA256 STREQUAL SF_LUA_SHA256)
        message(STATUS "Discarding Lua archive with unexpected SHA-256")
        file(REMOVE "${SF_LUA_ARCHIVE}")
        file(REMOVE_RECURSE "${SF_LUA_ROOT}")
    endif()
endif()
if(NOT EXISTS "${SF_LUA_ARCHIVE}")
    file(DOWNLOAD
        "https://www.lua.org/ftp/lua-${SF_LUA_VERSION}.tar.gz"
        "${SF_LUA_ARCHIVE}"
        EXPECTED_HASH "SHA256=${SF_LUA_SHA256}"
        STATUS SF_LUA_DOWNLOAD_STATUS
        TLS_VERIFY ON)
    list(GET SF_LUA_DOWNLOAD_STATUS 0 SF_LUA_DOWNLOAD_CODE)
    list(GET SF_LUA_DOWNLOAD_STATUS 1 SF_LUA_DOWNLOAD_MESSAGE)
    if(NOT SF_LUA_DOWNLOAD_CODE EQUAL 0)
        file(REMOVE "${SF_LUA_ARCHIVE}")
        message(FATAL_ERROR
            "Could not download pinned Lua ${SF_LUA_VERSION}: ${SF_LUA_DOWNLOAD_MESSAGE}")
    endif()
endif()
if(NOT EXISTS "${SF_LUA_ROOT}/src/lapi.c")
    file(REMOVE_RECURSE "${SF_LUA_ROOT}")
    file(ARCHIVE_EXTRACT INPUT "${SF_LUA_ARCHIVE}" DESTINATION "${SF_LUA_CACHE}")
endif()

set(SF_LUA_SRC "${SF_LUA_ROOT}/src")
add_library(lua54_sandbox STATIC
    "${SF_LUA_SRC}/lapi.c"
    "${SF_LUA_SRC}/lcode.c"
    "${SF_LUA_SRC}/lctype.c"
    "${SF_LUA_SRC}/ldebug.c"
    "${SF_LUA_SRC}/ldo.c"
    "${SF_LUA_SRC}/ldump.c"
    "${SF_LUA_SRC}/lfunc.c"
    "${SF_LUA_SRC}/lgc.c"
    "${SF_LUA_SRC}/llex.c"
    "${SF_LUA_SRC}/lmem.c"
    "${SF_LUA_SRC}/lobject.c"
    "${SF_LUA_SRC}/lopcodes.c"
    "${SF_LUA_SRC}/lparser.c"
    "${SF_LUA_SRC}/lstate.c"
    "${SF_LUA_SRC}/lstring.c"
    "${SF_LUA_SRC}/ltable.c"
    "${SF_LUA_SRC}/ltm.c"
    "${SF_LUA_SRC}/lundump.c"
    "${SF_LUA_SRC}/lvm.c"
    "${SF_LUA_SRC}/lzio.c"
    "${SF_LUA_SRC}/lauxlib.c"
    "${SF_LUA_SRC}/lbaselib.c"
    "${SF_LUA_SRC}/lmathlib.c"
    "${SF_LUA_SRC}/lstrlib.c"
    "${SF_LUA_SRC}/ltablib.c"
    "${SF_LUA_SRC}/lutf8lib.c")
set_target_properties(lua54_sandbox PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(lua54_sandbox PUBLIC "${SF_LUA_SRC}")
if(ANDROID)
    target_compile_definitions(lua54_sandbox PRIVATE LUA_USE_C89)
endif()

add_library(sfpack_runtime SHARED src/pack_primitives.cpp src/pack_ocr.cpp src/pack_lua_sandbox.cpp)
target_include_directories(sfpack_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(sfpack_runtime PRIVATE cxx_std_17)
target_compile_options(sfpack_runtime PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(sfpack_runtime PRIVATE lua54_sandbox)
if(UNIX AND NOT APPLE)
    target_link_libraries(sfpack_runtime PRIVATE m)
endif()

# The Android sub-build reuses this directory as a cross-compiled library;
# keep the host-only memory regression executable out of that APK graph.
include(CTest)
if(BUILD_TESTING AND NOT ANDROID)
    add_executable(mapassist_exact_roi_cache_test tests/exact_roi_cache_test.cpp)
    target_compile_features(mapassist_exact_roi_cache_test PRIVATE cxx_std_17)
    target_compile_options(mapassist_exact_roi_cache_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
    target_include_directories(mapassist_exact_roi_cache_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME mapassist_exact_roi_cache COMMAND mapassist_exact_roi_cache_test)
    add_executable(mapassist_perception_memory_test tests/perception_memory_test.cpp)
    target_compile_features(mapassist_perception_memory_test PRIVATE cxx_std_17)
    target_include_directories(mapassist_perception_memory_test
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mapassist_perception_memory_test PRIVATE mapassist)
    add_test(NAME mapassist_perception_memory
             COMMAND mapassist_perception_memory_test)

    add_executable(mapassist_minimap_relation_test tests/minimap_relation_test.cpp)
    target_compile_features(mapassist_minimap_relation_test PRIVATE cxx_std_17)
    target_include_directories(mapassist_minimap_relation_test
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(mapassist_minimap_relation_test PRIVATE mapassist)
    add_test(NAME mapassist_minimap_relation
             COMMAND mapassist_minimap_relation_test)

    add_executable(mapassist_yolox_contract_test tests/yolox_contract_test.cpp)
    target_compile_features(mapassist_yolox_contract_test PRIVATE cxx_std_17)
    target_include_directories(mapassist_yolox_contract_test
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME mapassist_yolox_contract
             COMMAND mapassist_yolox_contract_test)

    add_executable(mapassist_diagnostic_pixels_test tests/diagnostic_pixels_test.cpp)
    target_compile_features(mapassist_diagnostic_pixels_test PRIVATE cxx_std_17)
    target_compile_options(mapassist_diagnostic_pixels_test
                           PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
    target_include_directories(mapassist_diagnostic_pixels_test
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME mapassist_diagnostic_pixels
             COMMAND mapassist_diagnostic_pixels_test)

    add_executable(sfpack_runtime_test tests/pack_runtime_test.cpp)
    target_compile_features(sfpack_runtime_test PRIVATE cxx_std_17)
    target_compile_options(sfpack_runtime_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
    target_include_directories(sfpack_runtime_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(sfpack_runtime_test PRIVATE sfpack_runtime)
    add_test(NAME sfpack_runtime COMMAND sfpack_runtime_test)
endif()
