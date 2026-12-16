# bondctl: installs and drives the MyOBS bonding server on a rented Linux server over SSH (bondctl.hpp).
# Plain C++ and libssh 0.12.2 (static, Mbed TLS 3.6.7 backend): no libobs, no Qt. Built as part of MyOBS
# (add_subdirectory from the top CMakeLists.txt; the app links myobs-bondctl) or on its own for the Linux test
# (cmake -S bondctl -DMYOBS_LIBSSH_DIR=... : also builds bondctl-test).
# MYOBS_LIBSSH_DIR: the install prefix of libssh and its Mbed TLS (ci/build-app.ps1 on Windows,
# ci/build-libssh.sh on Linux): include/libssh, include/mbedtls, lib/.
cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(myobs-bondctl LANGUAGES C CXX)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(MYOBS_BONDCTL_STANDALONE ON)
endif()

if(NOT MYOBS_LIBSSH_DIR OR NOT EXISTS "${MYOBS_LIBSSH_DIR}/include/libssh/libssh.h")
  message(FATAL_ERROR "bondctl needs libssh: set MYOBS_LIBSSH_DIR to its install prefix (ci/build-app.ps1, ci/build-libssh.sh); "
                      "got '${MYOBS_LIBSSH_DIR}'")
endif()

# the version of the server program MyOBS ships = the MyOBS version (bond.yml builds myobs-bond with it)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt" _myobs_project REGEX "project\\(myobs VERSION")
string(REGEX REPLACE ".*VERSION ([0-9.]+).*" "\\1" MYOBS_BONDCTL_VERSION "${_myobs_project}")

set(_ssh_lib_dir "${MYOBS_LIBSSH_DIR}/lib")
find_library(MYOBS_LIBSSH_LIBRARY NAMES ssh libssh PATHS "${_ssh_lib_dir}" NO_DEFAULT_PATH REQUIRED)
find_library(MYOBS_LIBSSH_MBEDCRYPTO NAMES mbedcrypto PATHS "${_ssh_lib_dir}" NO_DEFAULT_PATH REQUIRED)
find_library(MYOBS_LIBSSH_EVEREST NAMES everest PATHS "${_ssh_lib_dir}" NO_DEFAULT_PATH)
find_library(MYOBS_LIBSSH_P256M NAMES p256m PATHS "${_ssh_lib_dir}" NO_DEFAULT_PATH)
message(STATUS "bondctl: libssh ${MYOBS_LIBSSH_LIBRARY}, Mbed TLS ${MYOBS_LIBSSH_MBEDCRYPTO}, server version ${MYOBS_BONDCTL_VERSION}")

add_library(myobs-bondctl STATIC bondctl.cpp bondctl.hpp)
target_include_directories(myobs-bondctl PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${MYOBS_LIBSSH_DIR}/include")
target_compile_definitions(myobs-bondctl PRIVATE LIBSSH_STATIC=1 MYOBS_BOND_VERSION="${MYOBS_BONDCTL_VERSION}")
target_link_libraries(myobs-bondctl PRIVATE "${MYOBS_LIBSSH_LIBRARY}" "${MYOBS_LIBSSH_MBEDCRYPTO}")
foreach(_l IN ITEMS MYOBS_LIBSSH_EVEREST MYOBS_LIBSSH_P256M)
  if(${_l})
    target_link_libraries(myobs-bondctl PRIVATE "${${_l}}")
  endif()
endforeach()
if(WIN32)
  target_link_libraries(myobs-bondctl PRIVATE iphlpapi ws2_32 bcrypt shell32 advapi32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(myobs-bondctl PRIVATE Threads::Threads)
endif()
if(MSVC)
  target_compile_options(myobs-bondctl PRIVATE /W3 /utf-8)
else()
  target_compile_options(myobs-bondctl PRIVATE -Wall -Wextra)
endif()

# the test: against a real server on Linux (bond.yml); «selftest» (no server) after the Windows build (ci/build-app.ps1)
add_executable(bondctl-test test/bondctl-test.cpp)
target_link_libraries(bondctl-test PRIVATE myobs-bondctl)
