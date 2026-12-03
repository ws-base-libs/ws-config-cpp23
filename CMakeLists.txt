cmake_minimum_required(VERSION 3.25)

project(ws-config-cpp23
  VERSION 0.2.0
  DESCRIPTION "Domain-free C++23 JSON config primitives, three-tier configuration loader, schema/whitelist validator, and hot-reload differ"
  LANGUAGES CXX
)

set(WS_ERROR_SOURCE_DIR "" CACHE PATH "Path to ws-error-cpp23 source directory")

if(NOT TARGET ws-error-cpp23)
  set(_ws_error_candidates "")
  if(WS_ERROR_SOURCE_DIR)
    list(APPEND _ws_error_candidates "${WS_ERROR_SOURCE_DIR}")
  endif()
  if(DEFINED ENV{WS_ROOT} AND NOT "$ENV{WS_ROOT}" STREQUAL "")
    list(APPEND _ws_error_candidates "$ENV{WS_ROOT}/ws-libs/ws-error-cpp23")
  endif()
  list(APPEND _ws_error_candidates "${CMAKE_CURRENT_SOURCE_DIR}/../ws-error-cpp23")

  set(_ws_error_resolved "")
  foreach(_candidate IN LISTS _ws_error_candidates)
    if(EXISTS "${_candidate}/CMakeLists.txt")
      set(_ws_error_resolved "${_candidate}")
      break()
    endif()
  endforeach()

  if(NOT _ws_error_resolved)
    message(FATAL_ERROR
      "ws-config-cpp23 could not locate ws-error-cpp23. "
      "Link an existing ws-error-cpp23 target, set -DWS_ERROR_SOURCE_DIR=<path>, "
      "set WS_ROOT containing ws-libs/ws-error-cpp23, or place ws-error-cpp23 at ../ws-error-cpp23.")
  endif()

  add_subdirectory(
    "${_ws_error_resolved}"
    "${CMAKE_CURRENT_BINARY_DIR}/_deps/ws-error-cpp23"
    EXCLUDE_FROM_ALL
  )
endif()

if(NOT TARGET nlohmann_json::nlohmann_json)
  find_package(nlohmann_json CONFIG REQUIRED)
endif()

add_library(ws-config-cpp23 STATIC
  src/config_loader.cpp
)
add_library(ws::config ALIAS ws-config-cpp23)

target_compile_features(ws-config-cpp23 PUBLIC cxx_std_23)
set_target_properties(ws-config-cpp23 PROPERTIES
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
)

target_include_directories(ws-config-cpp23
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(ws-config-cpp23
  PUBLIC
    ws-error-cpp23
    nlohmann_json::nlohmann_json
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(ws-config-cpp23 PRIVATE -Wall -Wextra -Werror)
endif()

option(WS_CONFIG_BUILD_TESTS "Build ws-config-cpp23 unit tests" ${PROJECT_IS_TOP_LEVEL})
set(WS_CONFIG_DEFAULT_TEST_TIMEOUT 5 CACHE STRING "Default CTest timeout in seconds")

if(WS_CONFIG_BUILD_TESTS)
  include(CTest)
  enable_testing()

  if(NOT TARGET Catch2::Catch2WithMain)
    find_package(Catch2 3 CONFIG REQUIRED)
  endif()
  include(Catch)

  add_executable(ws-config-cpp23-tests
    tests/config_test.cpp
  )
  target_link_libraries(ws-config-cpp23-tests
    PRIVATE
      ws::config
      Catch2::Catch2WithMain
  )
  set_target_properties(ws-config-cpp23-tests PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ws-config-cpp23-tests PRIVATE -Wall -Wextra -Werror)
  endif()

  catch_discover_tests(ws-config-cpp23-tests
    PROPERTIES
      TIMEOUT ${WS_CONFIG_DEFAULT_TEST_TIMEOUT}
  )
endif()
