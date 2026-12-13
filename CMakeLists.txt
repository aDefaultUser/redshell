cmake_minimum_required(VERSION 3.25)
project(redshell LANGUAGES CXX)

# The native player builds on Linux with GCC or Clang. Every target turns off
# floating-point contraction so results match across compilers.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR "RedShell needs GCC or Clang")
endif()

enable_testing()
add_subdirectory(native)
add_subdirectory(gameplay)
