cmake_minimum_required(VERSION 3.20)
project(durango_recomp C CXX)
set(CMAKE_CXX_STANDARD 20)
foreach(o TOOLS EXAMPLES DOXYGEN TESTS)
  set(ZYDIS_BUILD_${o} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/zydis zydis)
set(SRC recomp.cpp emit_int.cpp emit_vec.cpp)
# command line analyser for the PC: recomp <module.exe|dll> [more modules...]
add_executable(recomp ${SRC} main.cpp)
target_link_libraries(recomp PRIVATE Zydis)
# shared library for fuzz.py
add_library(recompdll SHARED ${SRC} main.cpp)
target_link_libraries(recompdll PRIVATE Zydis)
