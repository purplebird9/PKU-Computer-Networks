# Build the teaching lab by default in the course repository.
option(NS3LAB_ENABLE "Build the LLM-5P teaching lab" ON)
if(NOT NS3LAB_ENABLE)
  return()
endif()

option(NS3LAB_FETCH_GTEST "Download GoogleTest if not installed" OFF)
set(_instructor_default OFF)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/reference/solution.cc")
  set(_instructor_default ON)
endif()
option(NS3LAB_BUILD_REFERENCE "Build instructor solution" ${_instructor_default})
option(NS3LAB_BUILD_HIDDEN "Build instructor test cases" ${_instructor_default})

find_package(GTest 1.15 QUIET CONFIG)
if(NOT GTest_FOUND)
  if(NOT NS3LAB_FETCH_GTEST)
    message(FATAL_ERROR "Install GoogleTest >= 1.15 or set NS3LAB_FETCH_GTEST=ON. Offline: set FETCHCONTENT_SOURCE_DIR_GOOGLETEST.")
  endif()
  include(FetchContent)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(googletest)
  # Parent ns-3 warnings-as-errors must not turn third-party warnings into failures.
  foreach(_gtest_target gtest gtest_main)
    target_compile_options(${_gtest_target} PRIVATE
      $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wno-error>
      $<$<CXX_COMPILER_ID:MSVC>:/WX->)
  endforeach()
endif()

add_library(ns3lab-framework STATIC framework/model.cc framework/runtime.cc)
target_include_directories(ns3lab-framework PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ns3lab-framework PUBLIC
  ${libcore} ${libnetwork} ${libinternet} ${libpoint-to-point})

set(_test_sources tests/main.cc tests/public-tests.cc)
if(NS3LAB_BUILD_HIDDEN)
  list(APPEND _test_sources instructor/hidden-tests.cc)
endif()

foreach(_variant solution reference)
  if(_variant STREQUAL "reference" AND NOT NS3LAB_BUILD_REFERENCE)
    continue()
  endif()
  set(_exec_prefix llm-5p)
  set(_solution_source solution.cc)
  if(_variant STREQUAL "reference")
    set(_exec_prefix llm-5p-reference)
    set(_solution_source reference/solution.cc)
  endif()
  add_library(ns3lab-${_variant} STATIC ${_solution_source})
  target_link_libraries(ns3lab-${_variant} PUBLIC ns3lab-framework)
  set(_variant_test_sources ${_test_sources})
  if(_variant STREQUAL "reference")
    list(APPEND _variant_test_sources instructor/regression-tests.cc)
  endif()
  build_exec(
    EXECNAME ${_exec_prefix}-tests
    EXECUTABLE_DIRECTORY_PATH ${CMAKE_OUTPUT_DIRECTORY}/scratch/llm-5p/
    SOURCE_FILES ${_variant_test_sources}
    LIBRARIES_TO_LINK ns3lab-${_variant} GTest::gtest
    IGNORE_PCH
  )
  if(ENABLE_TESTS AND _variant STREQUAL "solution")
    get_scratch_prefix(_lab_prefix)
    # An intentionally unfinished submission must not fail the repository-wide CTest run.
    set_tests_properties(ctest-${_lab_prefix}${_exec_prefix}-tests
                         PROPERTIES DISABLED TRUE)
  endif()
  build_exec(
    EXECNAME ${_exec_prefix}-demo
    EXECUTABLE_DIRECTORY_PATH ${CMAKE_OUTPUT_DIRECTORY}/scratch/llm-5p/
    SOURCE_FILES demo.cc
    LIBRARIES_TO_LINK ns3lab-${_variant}
    IGNORE_PCH
  )
  if(ENABLE_TESTS AND _variant STREQUAL "solution")
    set_tests_properties(ctest-${_lab_prefix}${_exec_prefix}-demo
                         PROPERTIES DISABLED TRUE)
  endif()
endforeach()

if(NS3LAB_BUILD_REFERENCE)
  build_exec(
    EXECNAME llm-5p-scoring-fixture
    EXECUTABLE_DIRECTORY_PATH ${CMAKE_OUTPUT_DIRECTORY}/scratch/llm-5p/
    SOURCE_FILES tests/main.cc instructor/scoring-fixture.cc
    LIBRARIES_TO_LINK GTest::gtest
    IGNORE_PCH
  )
endif()
