# Set source files
set(WW3D2_SRC
    aabtree.cpp
    aabtreebuilder.cpp
    agg_def.cpp
    animatedsoundmgr.cpp
    animobj.cpp
    assetmgr.cpp
    assetstatus.cpp
    bitmaphandler.cpp
    bmp2d.cpp
    boxrobj.cpp
    bwrender.cpp
    camera.cpp
    collect.cpp
    coltest.cpp
    composite.cpp
    dazzle.cpp
    ddsfile.cpp
    hdtexture.cpp
    decalmsh.cpp
    decalsys.cpp
    distlod.cpp
    dx8caps.cpp
    dx8fvf.cpp
    dx8indexbuffer.cpp
    dx8polygonrenderer.cpp
    dx8renderer.cpp
    dx8rendererdebugger.cpp
    dx8texman.cpp
    dx8vertexbuffer.cpp
    dx8wrapper.cpp
    rhi/rhi.cpp
    dynamesh.cpp
    font3d.cpp
    formconv.cpp
    framgrab.cpp
    hanim.cpp
    hanimmgr.cpp
    hcanim.cpp
    hlod.cpp
    hmdldef.cpp
    hmorphanim.cpp
    hrawanim.cpp
    htree.cpp
    htreemgr.cpp
    intersec.cpp
    layer.cpp
    light.cpp
    lightenvironment.cpp
    line3d.cpp
    linegrp.cpp
    mapper.cpp
    matinfo.cpp
    matpass.cpp
    matrixmapper.cpp
    mesh.cpp
    meshbuild.cpp
    meshdam.cpp
    meshgeometry.cpp
    meshmatdesc.cpp
    meshmdl.cpp
    meshmdlio.cpp
    metalmap.cpp
    missingtexture.cpp
    motchan.cpp
    nullrobj.cpp
    part_buf.cpp
    part_emt.cpp
    part_ldr.cpp
    pivot.cpp
    pointgr.cpp
    fireparticles.cpp
    polyinfo.cpp
    predlod.cpp
    prim_anim.cpp
    projector.cpp
    proto.cpp
    render2d.cpp
    render2dsentence.cpp
    renderobjectrecycler.cpp
    rendobj.cpp
    rinfo.cpp
    ringobj.cpp
    scene.cpp
    segline.cpp
    seglinerenderer.cpp
    shader.cpp
    shattersystem.cpp
    snappts.cpp
    sortingrenderer.cpp
    soundrobj.cpp
    sphereobj.cpp
    statistics.cpp
    stripoptimizer.cpp
    surfaceclass.cpp
    texfcach.cpp
    texproject.cpp
    texture.cpp
    textureloader.cpp
    texturethumbnail.cpp
    vertmaterial.cpp
    visrasterizer.cpp
    w3d_dep.cpp
    w3d_util.cpp
    ww3d.cpp
    ww3dformat.cpp
    aabtree.h
    aabtreebuilder.h
    agg_def.h
    animatedsoundmgr.h
    animobj.h
    assetmgr.h
    assetstatus.h
    bitmaphandler.h
    bmp2d.h
    boxrobj.h
    bwrender.h
    camera.h
    collect.h
    colorspace.h
    coltest.h
    coltype.h
    composite.h
    dazzle.h
    ddsfile.h
    hdtexture.h
    decalmsh.h
    decalsys.h
    distlod.h
    dllist.h
    dx8caps.h
    dx8fvf.h
    dx8indexbuffer.h
    dx8list.h
    dx8polygonrenderer.h
    dx8renderer.h
    dx8rendererdebugger.h
    dx8texman.h
    dx8vertexbuffer.h
    dx8wrapper.h
    rhi/rhi.h
    dynamesh.h
    font3d.h
    formconv.h
    framgrab.h
    hanim.h
    hanimmgr.h
    hcanim.h
    hlod.h
    hmdldef.h
    hmorphanim.h
    hrawanim.h
    htree.h
    htreemgr.h
    intersec.h
    intersec.inl
    inttest.h
    layer.h
    light.h
    lightenvironment.h
    line3d.h
    linegrp.h
    mapper.h
    matinfo.h
    matpass.h
    matrixmapper.h
    mesh.h
    meshbuild.h
    meshdam.h
    meshgeometry.h
    meshmatdesc.h
    meshmdl.h
    metalmap.h
    missingtexture.h
    motchan.h
    nullrobj.h
    part_buf.h
    part_emt.h
    part_ldr.h
    pivot.h
    pointgr.h
    polyinfo.h
    predlod.h
    prim_anim.h
    projector.h
    proto.h
    proxy.h
    rddesc.h
    render2d.h
    render2dsentence.h
    renderobjectrecycler.h
    rendobj.h
    rinfo.h
    ringobj.h
    robjlist.h
    scene.h
    segline.h
    seglinerenderer.h
    shader.h
    shattersystem.h
    snappts.h
    sortingrenderer.h
    soundrobj.h
    sphereobj.h
    statistics.h
    stripoptimizer.h
    surfaceclass.h
    texfcach.h
    texproject.h
    texture.h
    textureloader.h
    texturethumbnail.h
    vertmaterial.h
    visrasterizer.h
    w3d_dep.h
    w3d_file.h
    w3d_obsolete.h
    w3d_util.h
    w3derr.h
    ww3d.h
    ww3dformat.h
    ww3dids.h
    ww3dtrig.h
)

# Targets to build.
add_library(ww3d2 STATIC)

target_link_libraries(ww3d2 PRIVATE
    wwcommon
    wwlib
    vfw32
    winmm
)

if(TARGET Freetype::Freetype)
    target_link_libraries(ww3d2 PUBLIC Freetype::Freetype)
endif()

target_sources(ww3d2 PRIVATE ${WW3D2_SRC})

# Vulkan renderer (needs volk, vulkan-headers, VulkanMemoryAllocator and glslangValidator).
find_package(volk CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
set(WW3D2_VULKAN_SRC
    rhi/vulkan/vk_common.h
    rhi/vulkan/vk_device.cpp
    rhi/vulkan/vk_device.h
    rhi/vulkan/vk_dlss.cpp
    rhi/vulkan/vk_dlss.h
    rhi/vulkan/vk_reflex.cpp
    rhi/vulkan/vk_reflex.h
    rhi/vulkan/vk_draw.cpp
    rhi/vulkan/vk_fsr.cpp
    rhi/vulkan/vk_fsr.h
    rhi/vulkan/vk_format.cpp
    rhi/vulkan/vk_interface.cpp
    rhi/vulkan/vk_reference_caps.inl
    rhi/vulkan/vk_resources.cpp
    rhi/vulkan/vk_raytrace.cpp
    rhi/vulkan/vk_volumetric.cpp
    rhi/vulkan/vk_profile.cpp
    rhi/vulkan/vk_geometry.cpp
    rhi/vulkan/vk_surface.cpp
    rhi/vulkan/vk_smoke.cpp
    rhi/vulkan/vk_fire.cpp
    rhi/vulkan/vk_grass.cpp
    rhi/vulkan/vk_trees.cpp
    rhi/vulkan/vk_traces.cpp
    rhi/vulkan/vk_tracetextures.cpp
    rhi/vulkan/vk_dynlight.cpp
    rhi/vulkan/vk_hdr.cpp
    rhi/vulkan/vk_post.cpp
    rhi/vulkan/vk_water.cpp
    rhi/vulkan/vk_rocks.cpp
    rhi/vulkan/vk_rockmap.cpp
    rhi/vulkan/vk_weather.cpp
    rhi/vulkan/vk_scene.cpp
    rhi/vulkan/vk_upscale.cpp
    rhi/vulkan/vk_vma.cpp
)
# Fixed-function emulation shaders, compiled to SPIR-V headers at build time.
find_program(GLSLANG_VALIDATOR glslangValidator
    HINTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools/glslang" "$ENV{VULKAN_SDK}/Bin" REQUIRED)
set(WW3D2_SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rhi/vulkan/shaders")
set(WW3D2_SHADER_OUT "${CMAKE_CURRENT_BINARY_DIR}/rhi_shaders")
file(MAKE_DIRECTORY "${WW3D2_SHADER_OUT}")
set(WW3D2_SHADER_HEADERS)
# <name>.<stage> -> <name>_<stage>.h with the array <name>_<stage>_spv
set(WW3D2_SHADERS ffp.vert ffp.frag motion.comp taau.comp rt_debug.comp rt_lighting.comp rt_denoise.comp rt_composite.comp rt_reflect.comp rt_gi.comp rt_gi_apply.comp rt_relight.comp rt_relight_apply.comp gamma.comp ffp_pn.tesc ffp_pn.tese rt_volumetric.comp rt_smoke.comp ffp_particle.vert grass.vert grass.frag tiberium.vert tiberium.frag tibmist.vert tibmist.frag tree.vert tree.frag rt_dynlight.comp hdr_bloom_down.comp hdr_bloom_up.comp hdr_tonemap.comp rt_water.comp post_focus.comp post_dof.comp post_mblur.comp rt_weather.comp rt_sparks.comp spark.vert spark.frag trace.vert trace.frag rt_surface.comp rt_copy_tiles.comp)
foreach(shader ${WW3D2_SHADERS})
    string(REPLACE "." "_" symbol "${shader}")
    set(header "${WW3D2_SHADER_OUT}/${symbol}.h")
    add_custom_command(
        OUTPUT "${header}"
        COMMAND "${GLSLANG_VALIDATOR}" -V --target-env vulkan1.3 --vn ${symbol}_spv
            -I"${WW3D2_SHADER_DIR}" -o "${header}" "${WW3D2_SHADER_DIR}/${shader}"
        DEPENDS "${WW3D2_SHADER_DIR}/${shader}" "${WW3D2_SHADER_DIR}/ffp_common.glsl" "${WW3D2_SHADER_DIR}/rt_common.glsl" "${WW3D2_SHADER_DIR}/rt_tiles.glsl" "${WW3D2_SHADER_DIR}/post_common.glsl" "${WW3D2_SHADER_DIR}/ffp_vert_body.glsl" "${WW3D2_SHADER_DIR}/clouds.glsl" "${WW3D2_SHADER_DIR}/sky_clouds.glsl" "${WW3D2_SHADER_DIR}/fire.glsl"
        COMMENT "Compiling ${shader}"
        VERBATIM)
    list(APPEND WW3D2_SHADER_HEADERS "${header}")
    list(APPEND WW3D2_VULKAN_SRC "rhi/vulkan/shaders/${shader}")
endforeach()
# ffp.frag once more for natural rock (rock.glsl, vk_rocks.cpp)
set(header "${WW3D2_SHADER_OUT}/ffp_rock_frag.h")
add_custom_command(
    OUTPUT "${header}"
    COMMAND "${GLSLANG_VALIDATOR}" -V --target-env vulkan1.3 -DROCK --vn ffp_rock_frag_spv
        -I"${WW3D2_SHADER_DIR}" -o "${header}" "${WW3D2_SHADER_DIR}/ffp.frag"
    DEPENDS "${WW3D2_SHADER_DIR}/ffp.frag" "${WW3D2_SHADER_DIR}/rock.glsl" "${WW3D2_SHADER_DIR}/ffp_common.glsl" "${WW3D2_SHADER_DIR}/crystal.glsl" "${WW3D2_SHADER_DIR}/cracks.glsl"
    COMMENT "Compiling ffp.frag for rock"
    VERBATIM)
list(APPEND WW3D2_SHADER_HEADERS "${header}")
list(APPEND WW3D2_VULKAN_SRC ${WW3D2_SHADER_HEADERS} rhi/vulkan/shaders/ffp_common.glsl rhi/vulkan/shaders/rt_common.glsl rhi/vulkan/shaders/post_common.glsl)
target_include_directories(ww3d2 PRIVATE "${WW3D2_SHADER_OUT}")
target_sources(ww3d2 PRIVATE ${WW3D2_VULKAN_SRC})
target_link_libraries(ww3d2 PRIVATE volk::volk_headers GPUOpen::VulkanMemoryAllocator)
target_compile_definitions(ww3d2 PRIVATE VK_NO_PROTOTYPES)

# DLSS through NVIDIA Streamline: headers only at build time, DLLs loaded at run time if present.
set(W3D_STREAMLINE_DIR "" CACHE PATH "NVIDIA Streamline SDK root (enables --upscaler dlss)")
if(W3D_STREAMLINE_DIR AND EXISTS "${W3D_STREAMLINE_DIR}/include/sl.h")
    target_include_directories(ww3d2 PRIVATE "${W3D_STREAMLINE_DIR}/include")
    target_compile_definitions(ww3d2 PRIVATE W3D_RHI_DLSS)
    target_link_libraries(ww3d2 PRIVATE wintrust crypt32)
    message(STATUS "DLSS (Streamline) support: ${W3D_STREAMLINE_DIR}")
endif()
# FSR through the AMD FidelityFX API: headers only at build time, DLLs loaded at run time if present.
set(W3D_FIDELITYFX_DIR "" CACHE PATH "AMD FidelityFX SDK root (enables --upscaler fsr)")
if(W3D_FIDELITYFX_DIR AND EXISTS "${W3D_FIDELITYFX_DIR}/Kits/FidelityFX/api/include/ffx_api.h")
    target_include_directories(ww3d2 PRIVATE
        "${W3D_FIDELITYFX_DIR}/Kits/FidelityFX/api/include"
        "${W3D_FIDELITYFX_DIR}/Kits/FidelityFX/upscalers/include")
    target_compile_definitions(ww3d2 PRIVATE W3D_RHI_FSR)
    message(STATUS "FSR (FidelityFX) support: ${W3D_FIDELITYFX_DIR}")
endif()

# This module needs building differently for the level editor
if (W3D_TOOLS)
    # Targets to build.
    add_library(ww3d2e STATIC)

    target_link_libraries(ww3d2e PRIVATE
        wwcommon
        wwlib
        vfw32
        winmm
    )

    if(TARGET Freetype::Freetype)
        target_link_libraries(ww3d2e PUBLIC Freetype::Freetype)
    endif()

    target_compile_definitions(ww3d2e PRIVATE PARAM_EDITING_ON)

    target_sources(ww3d2e PRIVATE ${WW3D2_SRC})
endif()
