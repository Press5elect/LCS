# PS5_GTALCS - the Vulkan renderer (renderer=vulkan): the title's own OpenGL ES on Vulkan 1.4
# (src/gfx/vk), with glslang for the game's shaders and the Vulkan Memory Allocator, both from
# vendor/ (tools/fetch-deps.sh). Zink stays the other backend (gfx_select.cpp chooses).
#   lcs_add_vkr(<target> <vulkan include dir>)
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
function(lcs_add_vkr target vulkan_include)
  set(vendor ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../vendor)
  set(src ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src)
  if(NOT EXISTS ${vendor}/glslang/CMakeLists.txt OR NOT EXISTS ${vendor}/vma/include/vk_mem_alloc.h)
    message(FATAL_ERROR "vendor/glslang or vendor/vma is missing: run tools/fetch-deps.sh")
  endif()
  if(NOT TARGET glslang)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
    set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(ENABLE_PCH OFF CACHE BOOL "" FORCE)
    set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${vendor}/glslang ${CMAKE_BINARY_DIR}/glslang EXCLUDE_FROM_ALL)
  endif()
  if(NOT TARGET lcs_vkr)
    add_library(lcs_vkr STATIC
      ${src}/gfx/vk/vk_dev.cpp ${src}/gfx/vk/glsl_vk.cpp ${src}/gfx/vk/gl_vk_state.cpp
      ${src}/gfx/vk/gl_vk_obj.cpp ${src}/gfx/vk/gl_vk_draw.cpp)
    set_target_properties(lcs_vkr PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_include_directories(lcs_vkr PUBLIC ${src} ${vulkan_include} PRIVATE ${vendor}/vma/include)
    target_link_libraries(lcs_vkr PUBLIC glslang glslang-default-resource-limits)
  endif()
  target_sources(${target} PRIVATE ${src}/gfx/gfx_vk.cpp ${src}/gfx/gfx_select.cpp)
  target_link_libraries(${target} PRIVATE lcs_vkr)
endfunction()
