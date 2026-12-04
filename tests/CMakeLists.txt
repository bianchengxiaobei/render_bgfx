add_executable(hbg_tests
    test_main.cpp
    app/test_backend.cpp
    asset/test_gltf.cpp
    core/test_handles.cpp
    core/test_math.cpp
    gfx/test_gfx_types.cpp
    gfx/test_uniform_layout.cpp
    render/test_contact_shadow.cpp
    render/test_cookie_atlas.cpp
    render/test_debug_display.cpp
    render/test_decal.cpp
    render/test_dynamic_resolution.cpp
    render/test_frame_settings.cpp
    render/test_graph_material.cpp
    render/test_draw_list.cpp
    render/test_environment.cpp
    render/test_light_shadow.cpp
    render/test_lighting.cpp
    render/test_light_list.cpp
    render/test_lightmap.cpp
    render/test_local_fog_volume.cpp
    render/test_planar_light.cpp
    render/test_planar_light_mesh.cpp
    render/test_planar_light_style.cpp
    render/test_planar_shadow.cpp
    render/test_material_texture_array.cpp
    render/test_deform_bounds.cpp
    render/test_pbr_atmosphere.cpp
    render/test_post_process.cpp
    render/test_reflection_probe.cpp
    render/test_prepass.cpp
    render/test_render_graph.cpp
    render/test_shadow.cpp
    render/test_shadow_settings.cpp
    render/test_ssao.cpp
    render/test_ssr.cpp
    render/test_ssgi.cpp
    render/test_view_state.cpp
    render/test_volumetric_fog.cpp
    render/test_volume.cpp
    host/test_sg_editor_host.cpp
)

target_link_libraries(hbg_tests PRIVATE hbg_app bimg_encode doctest::doctest)
if(HBG_ENABLE_DRACO)
    target_link_libraries(hbg_tests PRIVATE ${HBG_DRACO_TARGET})
    target_compile_definitions(hbg_tests PRIVATE HBG_HAS_DRACO=1)
endif()
if(HBG_ENABLE_BASISU)
    target_link_libraries(hbg_tests PRIVATE ${HBG_BASISU_TARGET})
    target_compile_definitions(hbg_tests PRIVATE HBG_HAS_BASISU=1)
endif()
target_compile_definitions(hbg_tests PRIVATE HBG_PROJECT_ROOT="${CMAKE_SOURCE_DIR}")
target_include_directories(hbg_tests PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
hbg_target_options(hbg_tests)

add_test(NAME hbg_tests COMMAND hbg_tests)

if(TARGET hbg AND HBG_PYTHON_EXECUTABLE)
    set(hbg_sg_vt_golden_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_golden/lit_graph.gltf)
    set(hbg_sg_vt_golden_script ${CMAKE_CURRENT_SOURCE_DIR}/run_sg_golden.cmake)
    if(WIN32)
        add_test(NAME hbg_sg_vt_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_golden_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_golden_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_golden_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_golden_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_golden_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_golden_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_aniso_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_aniso/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_aniso_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_aniso_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_aniso_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_aniso_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_aniso_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_aniso_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_aniso_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_aniso_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_aniso_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_aniso_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_two_stack_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_two_stack/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_two_stack_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_two_stack_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_two_stack_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_two_stack_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_two_stack_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_two_stack_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_low_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_low/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_low_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_low_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_low_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_low_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_low_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_low_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_low_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_low_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_low_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_low_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_two_stack_mixed_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_two_stack_mixed/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_two_stack_mixed_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_two_stack_mixed_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_mixed_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_mixed_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_two_stack_mixed_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_two_stack_mixed_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_two_stack_mixed_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_mixed_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_mixed_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_two_stack_mixed_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_two_stack_layers_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_two_stack_layers/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_two_stack_layers_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_two_stack_layers_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_layers_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_layers_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_two_stack_layers_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_two_stack_layers_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_two_stack_layers_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_layers_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_layers_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_two_stack_layers_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_single_stack_layers_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_single_stack_layers/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_single_stack_layers_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_single_stack_layers_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_single_stack_layers_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_single_stack_layers_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_single_stack_layers_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_single_stack_layers_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_single_stack_layers_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_single_stack_layers_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_single_stack_layers_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_single_stack_layers_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_stack_pressure_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_stack_pressure/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_stack_pressure_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_stack_pressure_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_stack_pressure_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_stack_pressure_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_stack_pressure_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_stack_pressure_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_stack_pressure_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_stack_pressure_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_stack_pressure_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_stack_pressure_golden_vulkan PROPERTIES TIMEOUT 180)

    foreach(hbg_sg_vt_address_mode repeat mirror)
        set(hbg_sg_vt_address_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_address_${hbg_sg_vt_address_mode}/lit_graph.gltf)
        if(WIN32)
            add_test(NAME hbg_sg_vt_address_${hbg_sg_vt_address_mode}_golden_d3d11
                COMMAND ${CMAKE_COMMAND}
                        -DHBG_EXE=$<TARGET_FILE:hbg>
                        -DHBG_BACKEND=d3d11
                        -DHBG_SCENE=${hbg_sg_vt_address_scene}
                        -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_address_${hbg_sg_vt_address_mode}_d3d11.png
                        -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_address_${hbg_sg_vt_address_mode}_d3d11.png
                        -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                        -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                        -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                        -P ${hbg_sg_vt_golden_script})
            set_tests_properties(hbg_sg_vt_address_${hbg_sg_vt_address_mode}_golden_d3d11 PROPERTIES TIMEOUT 180)
        endif()
        add_test(NAME hbg_sg_vt_address_${hbg_sg_vt_address_mode}_golden_vulkan
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=vulkan
                    -DHBG_SCENE=${hbg_sg_vt_address_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_address_${hbg_sg_vt_address_mode}_vulkan.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_address_${hbg_sg_vt_address_mode}_vulkan.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_address_${hbg_sg_vt_address_mode}_golden_vulkan PROPERTIES TIMEOUT 180)
    endforeach()

    set(hbg_sg_vt_lod_modes_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_lod_modes/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_lod_modes_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_lod_modes_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_lod_modes_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_lod_modes_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_lod_modes_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_lod_modes_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_lod_modes_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_lod_modes_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_lod_modes_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_lod_modes_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_pressure_isolation_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_stack_pressure_isolation/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_pressure_isolation_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_pressure_isolation_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_stack_pressure_isolation_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_stack_pressure_isolation_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_pressure_isolation_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_pressure_isolation_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_pressure_isolation_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_stack_pressure_isolation_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_stack_pressure_isolation_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_pressure_isolation_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_vertex_displacement_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_vertex_displacement/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_vertex_displacement_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_vertex_displacement_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_vertex_displacement_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_vertex_displacement_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_vertex_displacement_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_vertex_displacement_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_vertex_displacement_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_vertex_displacement_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_vertex_displacement_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_vertex_displacement_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_vt_deferred_scene ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/vt_two_stack_layers/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_vt_two_stack_layers_deferred_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_vt_deferred_scene}
                    -DHBG_LIT_MODE=deferred
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_layers_deferred_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_layers_deferred_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_vt_two_stack_layers_deferred_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_vt_two_stack_layers_deferred_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_vt_deferred_scene}
                -DHBG_LIT_MODE=deferred
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/vt_two_stack_layers_deferred_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/vt_two_stack_layers_deferred_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_vt_two_stack_layers_deferred_golden_vulkan PROPERTIES TIMEOUT 180)

    set(hbg_sg_property_gradient_lut_scene
        ${CMAKE_CURRENT_SOURCE_DIR}/render/assets/property_gradient_lut/lit_graph.gltf)
    if(WIN32)
        add_test(NAME hbg_sg_property_gradient_lut_golden_d3d11
            COMMAND ${CMAKE_COMMAND}
                    -DHBG_EXE=$<TARGET_FILE:hbg>
                    -DHBG_BACKEND=d3d11
                    -DHBG_SCENE=${hbg_sg_property_gradient_lut_scene}
                    -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/property_gradient_lut_d3d11.png
                    -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/property_gradient_lut_d3d11.png
                    -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                    -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                    -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                    -P ${hbg_sg_vt_golden_script})
        set_tests_properties(hbg_sg_property_gradient_lut_golden_d3d11 PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME hbg_sg_property_gradient_lut_golden_vulkan
        COMMAND ${CMAKE_COMMAND}
                -DHBG_EXE=$<TARGET_FILE:hbg>
                -DHBG_BACKEND=vulkan
                -DHBG_SCENE=${hbg_sg_property_gradient_lut_scene}
                -DHBG_GOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/shadergraph/golden/property_gradient_lut_vulkan.png
                -DHBG_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/property_gradient_lut_vulkan.png
                -DHBG_WORKDIR=${CMAKE_SOURCE_DIR}
                -DHBG_PYTHON=${HBG_PYTHON_EXECUTABLE}
                -DHBG_PYTHON_ARGS=${HBG_PYTHON_ARGS}
                -P ${hbg_sg_vt_golden_script})
    set_tests_properties(hbg_sg_property_gradient_lut_golden_vulkan PROPERTIES TIMEOUT 180)
endif()

if(TARGET hbg_dawnbake)
    add_executable(hbg_fake_dawn dawn/fake_dawn.cpp)
    hbg_target_options(hbg_fake_dawn)
    add_test(NAME dawnbake_result_poll
        COMMAND hbg_dawnbake --result-test $<TARGET_FILE:hbg_fake_dawn>)
    add_test(NAME dawnbake_job_lifecycle COMMAND hbg_dawnbake --job-lifecycle-test)
    add_test(NAME dawnbake_proto_sizes COMMAND hbg_dawnbake --proto-test)
    add_test(NAME dawnbake_mesh_export COMMAND hbg_dawnbake --mesh-test)
    add_test(NAME dawnbake_material_export COMMAND hbg_dawnbake --material-test)
    add_test(NAME dawnbake_light_export COMMAND hbg_dawnbake --light-test)
    add_test(NAME dawnbake_sky_export COMMAND hbg_dawnbake --sky-test)
    add_test(NAME dawnbake_uv_unwrap COMMAND hbg_dawnbake --uv-test)
    add_test(NAME dawnbake_atlas_pack COMMAND hbg_dawnbake --atlas-test)
    add_test(NAME dawnbake_t6_perf COMMAND hbg_dawnbake --t6-test)
    add_test(NAME dawnbake_scene_export COMMAND hbg_dawnbake --scene-export-test)
    if(HBG_PARCEL_AVAILABLE AND HBG_PARCEL_ASSIMP_ROOT)
        add_test(NAME dawnbake_parcel_import COMMAND hbg_dawnbake --parcel-test)
    endif()
    add_test(NAME dawnbake_config COMMAND hbg_dawnbake --dawn-config-test)
    add_test(NAME dawnbake_uv_dump COMMAND hbg_dawnbake --dump-uv=${CMAKE_CURRENT_BINARY_DIR}/dawn_uv_debug.png)
    add_test(NAME dawnbake_lmgz_reader COMMAND hbg_dawnbake --lmgz-test)
    add_test(NAME dawnbake_lmgz_binding COMMAND hbg_dawnbake --lmgz-bind-test)
    add_test(NAME dawnbake_sdfgz COMMAND hbg_dawnbake --sdfgz-test)
    add_test(NAME dawnbake_split COMMAND hbg_dawnbake --split-test)
    add_test(NAME dawnbake_job_atlas COMMAND hbg_dawnbake --job-atlas-test)
    add_test(NAME dawnbake_sh_atlas COMMAND hbg_dawnbake --sh-atlas-test)
    add_test(NAME dawnbake_sh_atlas_dds COMMAND hbg_dawnbake --sh-atlas-dds-test)
    add_test(NAME dawnbake_sh_atlas_dds_verify COMMAND hbg_dawnbake --sh-atlas-dds-verify-test)
    add_test(NAME dawnbake_sidecar_merge COMMAND hbg_dawnbake --sidecar-merge-test)
    add_test(NAME dawnbake_package_export COMMAND hbg_dawnbake --package-test)
    add_test(NAME dawnbake_process_driver COMMAND hbg_dawnbake --process-test)
    add_test(NAME dawnbake_protocol_version COMMAND hbg_dawnbake --protocol-version-test)
    if(HBG_BUILD_DAWN_GRPC)
        add_test(NAME dawnbake_agent_spec COMMAND hbg_dawnbake --agent-spec-test)
        add_test(NAME dawnbake_agent_upload COMMAND hbg_dawnbake --agent-upload-test)
        add_test(NAME dawnbake_agent_cache COMMAND hbg_dawnbake --agent-cache-test)
        add_test(NAME dawnbake_agent_multi_upload COMMAND hbg_dawnbake --agent-multi-upload-test)
        add_test(NAME dawnbake_agent_transfer COMMAND hbg_dawnbake --agent-transfer-test)
        add_test(NAME dawnbake_agent_download COMMAND hbg_dawnbake --agent-download-test)
        add_test(NAME dawnbake_agent_multi_download COMMAND hbg_dawnbake --agent-multi-download-test)
        add_test(NAME dawnbake_agent_download_files COMMAND hbg_dawnbake --agent-download-files-test)
    endif()
    add_test(NAME dawnbake_golden_structure
        COMMAND hbg_dawnbake --golden-test
                ${CMAKE_SOURCE_DIR}/tests/dawn/golden/min_scene)
    add_test(NAME dawnbake_golden_roundtrip
        COMMAND hbg_dawnbake --roundtrip
                ${CMAKE_SOURCE_DIR}/tests/dawn/golden/min_scene/11111111222222223333333344444444.scene
                ${CMAKE_SOURCE_DIR}/tests/dawn/golden/min_scene/11111111222222223333333344444444.jobs)
endif()

if(HBG_IDL_PYTHON_AVAILABLE)
    add_test(NAME hbg_idl_check
        COMMAND ${HBG_PYTHON_EXECUTABLE} ${HBG_PYTHON_ARGS}
                ${CMAKE_SOURCE_DIR}/tools/idl_gen.py
                --root ${CMAKE_SOURCE_DIR}
                --check)
endif()

if(HBG_PYTHON_EXECUTABLE)
    add_test(NAME shader_analysis_plan_check
        COMMAND ${HBG_PYTHON_EXECUTABLE} ${HBG_PYTHON_ARGS}
                ${CMAKE_SOURCE_DIR}/tools/shader_build.py
                --root ${CMAKE_SOURCE_DIR}
                --plan-check ${CMAKE_SOURCE_DIR}/shaders/variants.json)
endif()

