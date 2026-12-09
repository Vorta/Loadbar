# The pinned CMake maps CXX_STANDARD 23 to c++latest. Override before feature probes.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND
   CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "19.52.37032")
    set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "-std:c++23")
    set(CMAKE_CXX23_EXTENSION_COMPILE_OPTION "-std:c++23")
else()
    message(FATAL_ERROR "Use the pinned MSVC 14.52 via scripts/enter-dev-shell.ps1")
endif()
