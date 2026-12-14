# PS5_GTALCS - RTE (Runtime Texture Enhancement, RTE by Press5elect, GPL-3.0-or-later; its image
# making and schedule from OGBox, "OGBox by Press5elect"): the texture upscaling's library, from
# vendor/rte (tools/fetch-deps.sh), built as OGBox builds it. The title's side is
# src/gfx/rte_zink.cpp, on Zink's texture hooks (ps5/patches/mesa/0005).
#   lcs_add_rte(<vulkan include dir>)   -> the static library lcs_rte
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
function(lcs_add_rte vulkan_include)
  set(rte ${VENDOR}/rte)
  if(NOT EXISTS ${rte}/src/vk_backend.cpp)
    message(FATAL_ERROR "vendor/rte is missing: run tools/fetch-deps.sh")
  endif()
  add_library(lcs_rte STATIC
    ${rte}/src/cache.cpp ${rte}/src/classifier.cpp ${rte}/src/config.cpp ${rte}/src/reference.cpp
    ${rte}/src/reference_bc.cpp ${rte}/src/reference_fsr.cpp ${rte}/src/reference_fsrcnn.cpp
    ${rte}/src/reference_esr.cpp ${rte}/src/rte_c.cpp ${rte}/src/scaler.cpp ${rte}/src/scheduler.cpp
    ${rte}/src/shaders.cpp ${rte}/src/vk_backend.cpp ${rte}/src/rte_vk_c.cpp)
  set_target_properties(lcs_rte PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
  target_include_directories(lcs_rte PUBLIC ${rte}/include ${vulkan_include} PRIVATE ${rte}/src)
  # every Vulkan function from Zink's device (vkGetInstanceProcAddr, vkGetDeviceProcAddr)
  target_compile_definitions(lcs_rte PUBLIC VK_NO_PROTOTYPES LCS_RTE=1)
  # (the CPU references round as written, as RTE builds them)
  set_source_files_properties(${rte}/src/reference.cpp ${rte}/src/reference_fsr.cpp
    ${rte}/src/reference_fsrcnn.cpp ${rte}/src/reference_esr.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endfunction()
