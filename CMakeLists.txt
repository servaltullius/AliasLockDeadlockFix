cmake_minimum_required(VERSION 3.28)
project(AliasLockDeadlockFix VERSION 1.0.0 LANGUAGES CXX)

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

set(ALDF_BUILD_ROOT "G:/skyrim-build/AliasLockDeadlockFix" CACHE PATH "External build artifact root")
if(ALDF_TEST_HOOKS)
    set(ALDF_PACKAGE_DIR "${ALDF_BUILD_ROOT}/package-test" CACHE PATH "Package output directory")
    set(ALDF_INI "${CMAKE_CURRENT_SOURCE_DIR}/config/AliasLockDeadlockFix.test.ini")
else()
    set(ALDF_PACKAGE_DIR "${ALDF_BUILD_ROOT}/package" CACHE PATH "Package output directory")
    set(ALDF_INI "${CMAKE_CURRENT_SOURCE_DIR}/config/AliasLockDeadlockFix.ini")
endif()

find_package(CommonLibSSE CONFIG REQUIRED)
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

# Strip paths from __FILE__ and std::source_location strings.
file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" ALDF_SOURCE_PREFIX)
file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}" ALDF_BINARY_PREFIX)
file(TO_NATIVE_PATH "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include" ALDF_VCPKG_INCLUDE_PREFIX)
target_compile_options(${PROJECT_NAME} PRIVATE
    /Zc:preprocessor
    "/d1trimfile:${ALDF_SOURCE_PREFIX}"
    "/d1trimfile:${ALDF_BINARY_PREFIX}"
    "/d1trimfile:${ALDF_VCPKG_INCLUDE_PREFIX}"
)

set(ALDF_PLUGIN_DIR "${ALDF_PACKAGE_DIR}/SKSE/Plugins")
add_custom_target(package_mod
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ALDF_PLUGIN_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:AliasLockDeadlockFix>" "${ALDF_PLUGIN_DIR}/AliasLockDeadlockFix.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ALDF_INI}"
        "${ALDF_PLUGIN_DIR}/AliasLockDeadlockFix.ini"
    DEPENDS AliasLockDeadlockFix
    VERBATIM
)
