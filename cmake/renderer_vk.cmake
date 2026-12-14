# Vulkan renderer graft scaffold (see VULKAN_GRAFT.md in project notes).
# Quake3e renderervk transplant is planned, not yet integrated:
# ABI gap measured 2026-12-14 (clone REF_API_VERSION 14 / 85+85 entry
# points vs Quake3e 8 / 39+57). GL1 remains default and the Vita path.
if(NOT BUILD_CLIENT OR NOT BUILD_RENDERER_VULKAN)
    return()
endif()

message(FATAL_ERROR
    "BUILD_RENDERER_VULKAN is a scaffold only: the Quake3e renderervk "
    "graft is not integrated yet. See VULKAN_GRAFT.md for the measured "
    "plan. Use BUILD_RENDERER_GL1 (default) meanwhile.")
