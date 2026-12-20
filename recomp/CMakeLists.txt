cmake_minimum_required(VERSION 3.20)
project(durango_recomp C CXX)
set(CMAKE_CXX_STANDARD 20)
foreach(o TOOLS EXAMPLES DOXYGEN TESTS)
  set(ZYDIS_BUILD_${o} OFF CACHE BOOL "" FORCE)
endforeach()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/zydis zydis)
set(SRC recomp.cpp emit_int.cpp emit_vec.cpp)
# command line analyser for the PC: recomp <module.exe|dll> [more modules...]
add_executable(recomp ${SRC} main.cpp)
target_link_libraries(recomp PRIVATE Zydis)
# shared library for fuzz.py
add_library(recompdll SHARED ${SRC} main.cpp)
target_link_libraries(recompdll PRIVATE Zydis)

# A fixed build id lets a PC build and a cross build share one translation cache (development only).
set(RC_BUILD_ID "" CACHE STRING "fixed build id for the translation cache")
if(RC_BUILD_ID)
  target_compile_definitions(recomp PRIVATE RC_BUILD_ID="${RC_BUILD_ID}")
  target_compile_definitions(recompdll PRIVATE RC_BUILD_ID="${RC_BUILD_ID}")
endif()
