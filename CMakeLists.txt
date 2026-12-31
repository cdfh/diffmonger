cmake_minimum_required(VERSION 3.15)
project(diffmonger)

include(ExternalProject)
include(GNUInstallDirs)

ExternalProject_Add(libsodium
  SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/externals/libsodium
  CONFIGURE_COMMAND pwd && <SOURCE_DIR>/configure --prefix=<INSTALL_DIR>
  BUILD_COMMAND make -j${CMAKE_BUILD_PARALLEL_LEVEL}
  INSTALL_COMMAND make install
#  BUILD_IN_SOURCE 1
  BUILD_BYPRODUCTS <INSTALL_DIR>/lib/libsodium.a <INSTALL_DIR>/include
)

add_library(sodium_static STATIC IMPORTED GLOBAL)
add_dependencies(sodium_static libsodium)

ExternalProject_Get_Property(libsodium install_dir)
file(MAKE_DIRECTORY "${install_dir}/include")
set_target_properties(sodium_static PROPERTIES
  IMPORTED_LOCATION "${install_dir}/lib/libsodium.a"
  INTERFACE_INCLUDE_DIRECTORIES "${install_dir}/include"
)

add_subdirectory(libs/util)

# The core: every file of src/ but main.cpp, the command line
# (CommandLineInterface.cpp) and the drivers (src/drivers/), compiled once
# per driver. What the core needs of the build's driver it declares in
# src/Driver.hpp and src/RepositoryParams.hpp, and each driver's library
# defines (design.md §4.14, {concept:driver-per-build}).
file(GLOB core_sources CONFIGURE_DEPENDS
     "${CMAKE_SOURCE_DIR}/src/*.cpp" "${CMAKE_SOURCE_DIR}/src/*.hpp")
list(REMOVE_ITEM core_sources
     "${CMAKE_SOURCE_DIR}/src/main.cpp" "${CMAKE_SOURCE_DIR}/src/CommandLineInterface.cpp")
add_library(libdiffmonger STATIC ${core_sources})

add_dependencies(libdiffmonger sodium_static)  # Must come before using sodium_static

target_compile_options(libdiffmonger PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(libdiffmonger PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(libdiffmonger PUBLIC diffmonger-util PRIVATE sodium_static)
target_compile_features(libdiffmonger PUBLIC cxx_std_23)

# One build per backend driver (design.md §4.14): each directory of
# src/drivers/ is a driver. For each, libdiffmonger-<driver> is the driver
# and the command line compiled for it (with DIFFMONGER_BACKEND_IS_<DRIVER>,
# by which the command line includes the driver's Parameters.hpp), and the
# executable diffmonger-<driver> is it, main.cpp and the core. The library is
# of object files, all linked, so that the core finds in it what it declares
# whatever order the linker reads them in. BACKEND_DRIVERS chooses the
# drivers to build, all of them by default: cmake -DBACKEND_DRIVERS=zfs ..
file(GLOB driver_directories LIST_DIRECTORIES true RELATIVE "${CMAKE_SOURCE_DIR}/src/drivers"
     "${CMAKE_SOURCE_DIR}/src/drivers/*")
set(all_drivers "")
foreach(d IN LISTS driver_directories)
  if(IS_DIRECTORY "${CMAKE_SOURCE_DIR}/src/drivers/${d}")
    list(APPEND all_drivers "${d}")
  endif()
endforeach()
set(BACKEND_DRIVERS "${all_drivers}" CACHE STRING
    "The backend drivers to build, one executable diffmonger-<driver> each")

# groff renders the pages when building (design.md §4.14); running needs it
# not. Debian's and Fedora's groff-base suffice.
find_program(GROFF groff)
if(NOT GROFF)
  message(FATAL_ERROR "groff is needed to build (it renders the pages help shows): "
                      "install groff-base, or groff")
endif()

foreach(driver IN LISTS BACKEND_DRIVERS)
  if(NOT driver IN_LIST all_drivers)
    message(FATAL_ERROR "BACKEND_DRIVERS: no driver ${driver} (src/drivers/ has: ${all_drivers})")
  endif()
  set(dir "${CMAKE_SOURCE_DIR}/src/drivers/${driver}")
  file(GLOB driver_sources CONFIGURE_DEPENDS "${dir}/*.cpp" "${dir}/*.hpp")

  string(TOUPPER "${driver}" DRIVER)
  add_library(libdiffmonger-${driver} OBJECT ${driver_sources} src/CommandLineInterface.cpp)
  target_compile_definitions(libdiffmonger-${driver} PRIVATE DIFFMONGER_BACKEND_IS_${DRIVER})
  target_compile_options(libdiffmonger-${driver} PRIVATE -Wall -Wextra -Wpedantic -Werror)
  target_link_libraries(libdiffmonger-${driver} PUBLIC libdiffmonger)

  # The pages (design.md §4.14, {concept:roff-pages}): the generator,
  # linked with this build's command line, writes each page's roff into
  # pages/<driver>/man1; render-pages.cmake renders each through groff and
  # writes the texts into pages.cpp, compiled into diffmonger-<driver>, which
  # help prints where man cannot show the page. The roff is installed as man pages.
  add_executable(diffmonger-${driver}-pages src/pages-generator.cpp)
  target_link_libraries(diffmonger-${driver}-pages PRIVATE libdiffmonger-${driver})
  target_compile_options(diffmonger-${driver}-pages PRIVATE -Wall -Wextra -Wpedantic -Werror)
  set(pages "${CMAKE_BINARY_DIR}/pages/${driver}")
  add_custom_command(
    OUTPUT "${pages}/pages.cpp"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${pages}/man1"
    COMMAND diffmonger-${driver}-pages "${pages}/man1"
    COMMAND "${CMAKE_COMMAND}" -DGROFF=${GROFF} -DROFF_DIR=${pages}/man1
            -DOUTPUT=${pages}/pages.cpp -P "${CMAKE_SOURCE_DIR}/cmake/render-pages.cmake"
    DEPENDS diffmonger-${driver}-pages "${CMAKE_SOURCE_DIR}/cmake/render-pages.cmake"
    COMMENT "Rendering the pages of diffmonger-${driver}")

  add_executable(diffmonger-${driver} src/main.cpp "${pages}/pages.cpp")
  target_link_libraries(diffmonger-${driver} PRIVATE libdiffmonger-${driver})
  target_compile_options(diffmonger-${driver} PRIVATE -Wall -Wextra -Wpedantic -Werror)
  install(TARGETS diffmonger-${driver} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(DIRECTORY "${pages}/man1" DESTINATION ${CMAKE_INSTALL_MANDIR})
endforeach()

# The unit tests, and the simulation.
foreach(test IN ITEMS test/node test/serialisation test/formats test/keys test/discovery
                      test/encryption test/external-command simulation/disk-usage-analysis)
  get_filename_component(name "${test}" NAME)
  if(test MATCHES "^test/")
    set(name "${name}-test")
  endif()
  add_executable(${name} ${test}.cpp)
  target_link_libraries(${name} PUBLIC libdiffmonger PRIVATE sodium_static)
  target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
endforeach()

# The fake zfs (test/fake-zfs/fake-zfs.cpp), for the tests where ZFS is not
# available: built as build/fake-zfs/zfs, and never installed.
add_executable(fake-zfs test/fake-zfs/fake-zfs.cpp)
set_target_properties(fake-zfs PROPERTIES OUTPUT_NAME zfs
                      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/fake-zfs")
target_compile_features(fake-zfs PRIVATE cxx_std_23)
target_compile_options(fake-zfs PRIVATE -Wall -Wextra -Wpedantic -Werror)

# The website: the documentation and the man pages as HTML (target site).
include(cmake/site.cmake)
