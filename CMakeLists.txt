cmake_minimum_required(VERSION 3.28)
project(AliasLockDeadlockFix VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ALDF_UNIT_ONLY "Build the offline unit test executable without CommonLibSSE" OFF)
if(ALDF_UNIT_ONLY)
    add_executable(aldf_unit tests/unit.cpp)
    target_include_directories(aldf_unit PRIVATE src)
    return()
endif()

option(ALDF_TEST_HOOKS "Test build: add the in-game hang reproduction hooks (never ship this build)" OFF)

set(ALDF_BUILD_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/out" CACHE PATH "Build artifact root")
if(ALDF_TEST_HOOKS)
    set(ALDF_PACKAGE_DIR "${ALDF_BUILD_ROOT}/package-test" CACHE PATH "Package output directory")
    set(ALDF_INI "${CMAKE_CURRENT_SOURCE_DIR}/config/AliasLockDeadlockFix.test.ini")
else()
    set(ALDF_PACKAGE_DIR "${ALDF_BUILD_ROOT}/package" CACHE PATH "Package output directory")
    set(ALDF_INI "${CMAKE_CURRENT_SOURCE_DIR}/config/AliasLockDeadlockFix.ini")
endif()

set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(extern/CommonLibSSE-NG EXCLUDE_FROM_ALL)
include(extern/CommonLibSSE-NG/cmake/CommonLibSSE.cmake)

set(ALDF_SOURCES src/main.cpp)
if(ALDF_TEST_HOOKS)
    list(APPEND ALDF_SOURCES src/test_hooks.cpp src/test_paths.cpp)
endif()
add_commonlibsse_plugin(${PROJECT_NAME} USE_ADDRESS_LIBRARY SOURCES ${ALDF_SOURCES})
if(ALDF_TEST_HOOKS)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ALDF_TEST_HOOKS)
endif()
target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)
target_link_libraries(${PROJECT_NAME} PRIVATE version)

# Strip paths from __FILE__ and std::source_location strings in both libraries.
file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" ALDF_SOURCE_PREFIX)
file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}" ALDF_BINARY_PREFIX)
file(TO_NATIVE_PATH "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include" ALDF_VCPKG_INCLUDE_PREFIX)
set(ALDF_TRIM_FILE_OPTIONS
    "/d1trimfile:${ALDF_SOURCE_PREFIX}"
    "/d1trimfile:${ALDF_BINARY_PREFIX}"
    "/d1trimfile:${ALDF_VCPKG_INCLUDE_PREFIX}"
)
target_compile_options(${PROJECT_NAME} PRIVATE /Zc:preprocessor ${ALDF_TRIM_FILE_OPTIONS})
target_compile_options(CommonLibSSE PRIVATE ${ALDF_TRIM_FILE_OPTIONS})

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS COPYING NOTICE)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/COPYING" ALDF_COPYING)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE" ALDF_NOTICE)
set(ALDF_LICENSE "${CMAKE_CURRENT_BINARY_DIR}/AliasLockDeadlockFix-LICENSE.txt")
file(CONFIGURE OUTPUT "${ALDF_LICENSE}" CONTENT "${ALDF_COPYING}\n${ALDF_NOTICE}" @ONLY)

set(ALDF_PLUGIN_DIR "${ALDF_PACKAGE_DIR}/SKSE/Plugins")
add_custom_target(package_mod
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ALDF_PLUGIN_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:AliasLockDeadlockFix>" "${ALDF_PLUGIN_DIR}/AliasLockDeadlockFix.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ALDF_INI}"
        "${ALDF_PLUGIN_DIR}/AliasLockDeadlockFix.ini"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ALDF_LICENSE}" "${ALDF_PLUGIN_DIR}/AliasLockDeadlockFix-LICENSE.txt"
    DEPENDS AliasLockDeadlockFix
    VERBATIM
)
