cmake_minimum_required(VERSION 3.31)

# Toolchain stuff
if (DEFINED SCHIR_ROOT AND NOT DEFINED Schir_DIR)
  set(Schir_DIR ${SCHIR_ROOT}/lib/cmake/schir)
endif()
find_package(Schir REQUIRED CONFIG)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_C_COMPILER ${SCHIR_LLVM_TOOLS_DIR}/clang)
set(CMAKE_CXX_COMPILER ${SCHIR_LLVM_TOOLS_DIR}/clang++)

add_compile_options(-fplugin=${SCHIR_CLANG_PLUGIN_FILE}
                    -fpass-plugin=${SCHIR_LLVM_PASS_PLUGIN_FILE}
                    -fplugin-arg-SchirClang-prebuilt-module-path=${SCHIR_PREBUILD_MODULE_PATH}
                    -ftemplate-backtrace-limit=0
                    -Wall -Wextra)
add_compile_definitions(-DBOOST_HANA_CONFIG_ENABLE_STRING_UDL
                        -DBOOST_ASIO_NO_TYPEID)
include_directories(${SCHIR_MODULES_DIR})

# Nbdl project
project(nbdl_project)
enable_testing()

add_custom_target(check
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure --exclude-regex "individual"
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
  COMMENT "Running high level tests."
)

#TODO require
set(dom_test_dir ${CMAKE_BINARY_DIR}/utils/dom_test)
add_subdirectory(utils/dom_test)
if (EMSCRIPTEN)
  set(NBDL_TEST_COMMAND "node")
endif(EMSCRIPTEN)

# Hash the installed Schir plugins into a stamp that changes with their content.
set(schir_plugins_stamp ${CMAKE_BINARY_DIR}/schir_plugins.stamp)
set(schir_plugins ${SCHIR_CLANG_PLUGIN_FILE}
                  ${SCHIR_LLVM_PASS_PLUGIN_FILE}
                  ${SCHIR_LIB_DIR}/libNbdl.so)
add_custom_target(schir_plugins_stamp
  COMMAND ${CMAKE_COMMAND} "-DFILES=${schir_plugins}"
                           -DSTAMP=${schir_plugins_stamp}
                           -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/HashFiles.cmake
  BYPRODUCTS ${schir_plugins_stamp}
  VERBATIM)

# Recompile the sources of a target when the installed Schir plugins change.
function(nbdl_depend_on_schir_plugins target)
  add_dependencies(${target} schir_plugins_stamp)
  get_target_property(sources ${target} SOURCES)
  set_property(SOURCE ${sources} APPEND PROPERTY OBJECT_DEPENDS
               ${schir_plugins_stamp})
endfunction()

function(nbdl_add_test name_)
  string(REPLACE "/" "." name ${name_})
  add_executable("${name}" EXCLUDE_FROM_ALL ${ARGN})
  nbdl_depend_on_schir_plugins("${name}")
  add_dependencies(check "${name}")
  if (NBDL_ENABLE_MEMCHECK)
    add_test(
      NAME ${name}
      COMMAND ${Valgrind_EXECUTABLE} ${CMAKE_CURRENT_BINARY_DIR}/${name} --leak-check=full --error-exitcode=1
    )
  else()
    add_test(
      NAME ${name}
      COMMAND ${NBDL_TEST_COMMAND} ./${name}
      WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
  endif()
  add_custom_target(run.${name}
    COMMAND ${NBDL_TEST_COMMAND} ./${name}
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    COMMENT "Build and run test: ${name}"
  )
  add_dependencies(run.${name} ${name})
endfunction()

function(nbdl_catch_test_suite out suite_name)
  set(_catch_main ${nbdl_project_SOURCE_DIR}/test/catch_main.cpp)
  foreach(_source IN ITEMS ${ARGN})
    string(REPLACE ".cpp" "" __name ${_source})
    string(REPLACE "/" "." _name ${__name})
    list(APPEND _build_targets "individual.${suite_name}.${_name}")
    nbdl_add_test("individual.${suite_name}.${_name}" ${_catch_main} ${_source})
  endforeach()
  nbdl_add_test(${suite_name} ${_catch_main} ${ARGN})
  list(APPEND _build_targets "${suite_name}")
  set(${out} ${_build_targets} PARENT_SCOPE)
endfunction()

function(nbdl_add_dom_test name_)
  string(REPLACE "/" "." name ${name_})
  if (NOT EMSCRIPTEN)
    nbdl_add_test(${ARGV})
    return()
  endif(NOT EMSCRIPTEN)
  add_executable("${name}" EXCLUDE_FROM_ALL ${ARGN})
  nbdl_depend_on_schir_plugins("${name}")
  add_dependencies(check "${name}")
  add_dependencies(${name} utils.dom_test)
  get_target_property(link_flags_ ${name} LINK_FLAGS)
  set_target_properties(${name} PROPERTIES LINK_FLAGS
    "${link_flags} -lembind -s ASSERTIONS=1 -s ENVIRONMENT=web,node "
  )
  add_test(
    NAME ${name}
    COMMAND ${NBDL_TEST_COMMAND} ${dom_test_dir}/index.js ./${name}.js
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
  )
  add_custom_target(run.${name}
    COMMAND ${NBDL_TEST_COMMAND} ${dom_test_dir}/index.js ./${name}.js
    DEPENDS ${name} utils.dom_test
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    COMMENT "Build and run test: ${name}"
  )
endfunction()

function(nbdl_catch_dom_test_suite out suite_name)
  if (NOT EMSCRIPTEN)
    nbdl_catch_test_suite(${ARGV})
    return()
  endif(NOT EMSCRIPTEN)
  set(_catch_main ${nbdl_project_SOURCE_DIR}/test/catch_main.cpp)
  foreach(_source IN ITEMS ${ARGN})
    string(REPLACE ".cpp" "" _name ${_source})
    list(APPEND _build_targets "individual.${suite_name}.${_name}")
    nbdl_add_dom_test("individual.${suite_name}.${_name}" ${_catch_main} ${_source})
  endforeach()
  nbdl_add_dom_test(${suite_name} ${_catch_main} ${ARGN})
  list(APPEND _build_targets "${suite_name}")
  set(${out} ${_build_targets} PARENT_SCOPE)
endfunction()

if (${NBDL_USE_CATCH})
  add_definitions(-DNBDL_USE_CATCH)
endif (${NBDL_USE_CATCH})

if (${EMSCRIPTEN})
  # TODO don't use stringToAscii
  set(
    CMAKE_EXE_LINKER_FLAGS
    "${CMAKE_EXE_LINKER_FLAGS} -s EXPORTED_RUNTIME_METHODS=\"['stringToAscii']\" -s EXPORTED_FUNCTIONS=\"['_main', '_malloc', '_free']\"")
else (${EMSCRIPTEN})
  find_package(Threads)
endif (${EMSCRIPTEN})

find_library(JsonCpp jsoncpp)

if (${NBDL_HAS_UIKIT})
  #add_definitions(-fmodules)
  include_directories(
    /opt/sysroot/System/Library/Frameworks/UIKit.framework/Headers
    /opt/sysroot/System/Library/Frameworks
  )
endif (${NBDL_HAS_UIKIT})

include_directories(${nbdl_project_SOURCE_DIR}/include)

add_subdirectory(test)
add_subdirectory(example/tiles)
add_subdirectory(example/pipes)
add_subdirectory(include/nbdl ${CMAKE_BINARY_DIR}/include/nbdl)
#add_subdirectory(metabench)
add_subdirectory(cmake/modules)

install(FILES include/nbdl.hpp  DESTINATION include)
install(DIRECTORY include/nbdl  DESTINATION include)
install(DIRECTORY include/mpdef DESTINATION include)
