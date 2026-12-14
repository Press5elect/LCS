# The statically recompiled game code (tools/recomp64) in an iOS build. LCS_RECOMP_DIR names a
# folder recomp64.py wrote from the player's own copy of the game; it is never part of the
# repository, and a build that carries it must not be published.
set(LCS_RECOMP_DIR "" CACHE PATH "tools/recomp64 output to link into the iOS build (private builds only)")
function(lcs_add_recomp target root)
  target_sources(${target} PRIVATE ${root}/src/ios/recomp/runtime.cpp)
  if(NOT LCS_RECOMP_DIR)
    return()
  endif()
  file(GLOB rc_sources "${LCS_RECOMP_DIR}/recomp_*.c" "${LCS_RECOMP_DIR}/table.c")
  if(NOT rc_sources)
    message(FATAL_ERROR "LCS_RECOMP_DIR=${LCS_RECOMP_DIR} holds no recompiled code")
  endif()
  if(NOT TARGET lcs_recomp)
    add_library(lcs_recomp STATIC ${rc_sources})
    target_include_directories(lcs_recomp PRIVATE ${root}/src/ios/recomp)
    # the generated code relies on IEEE arithmetic exactly as written: no contraction, no fast math
    target_compile_options(lcs_recomp PRIVATE -O2 -ffp-contract=off -fno-fast-math -fno-strict-aliasing
                           -mcx16 -Wno-parentheses-equality -Wno-unused-label)
  endif()
  target_link_libraries(${target} PRIVATE lcs_recomp)
  set_source_files_properties(${root}/src/ios/recomp/runtime.cpp TARGET_DIRECTORY ${target}
                              PROPERTIES COMPILE_DEFINITIONS LCS_RECOMP=1)
  message(STATUS "iOS build with recompiled code from ${LCS_RECOMP_DIR}: a private build, never publish it")
endfunction()
