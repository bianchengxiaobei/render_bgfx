if(NOT DEFINED HBG_EXE OR NOT DEFINED HBG_BACKEND OR NOT DEFINED HBG_OUTPUT OR
   NOT DEFINED HBG_WORKDIR OR NOT DEFINED HBG_PYTHON)
    message(FATAL_ERROR "hbg_vfx_particle_sort: missing required variables")
endif()

set(scene "${CMAKE_CURRENT_LIST_DIR}/assets/vfx_transparent_batch_order.gltf")
set(effect_output "${HBG_OUTPUT}.effect.png")
file(REMOVE "${effect_output}" "${HBG_OUTPUT}")

execute_process(
    COMMAND "${HBG_EXE}" "--backend=${HBG_BACKEND}" "--render-test=${scene}" "--vfx-test"
            "--vfx-instancing" "--vfx-transparent-sort"
            "--frames=30" "--width=640" "--height=360" "--no-vsync"
            "--screenshot=${effect_output}"
    WORKING_DIRECTORY "${HBG_WORKDIR}"
    RESULT_VARIABLE effect_result
    OUTPUT_VARIABLE effect_log
    ERROR_VARIABLE effect_error)
if(NOT effect_result EQUAL 0)
    message(FATAL_ERROR "hbg_vfx_particle_sort: effect-level render failed (${effect_result})\n${effect_log}\n${effect_error}")
endif()

execute_process(
    COMMAND "${HBG_EXE}" "--backend=${HBG_BACKEND}" "--render-test=${scene}" "--vfx-test"
            "--vfx-instancing" "--vfx-particle-sort"
            "--frames=30" "--width=640" "--height=360" "--no-vsync"
            "--screenshot=${HBG_OUTPUT}"
    WORKING_DIRECTORY "${HBG_WORKDIR}"
    RESULT_VARIABLE particle_result
    OUTPUT_VARIABLE particle_log
    ERROR_VARIABLE particle_error)
if(NOT particle_result EQUAL 0)
    message(FATAL_ERROR "hbg_vfx_particle_sort: particle render failed (${particle_result})\n${particle_log}\n${particle_error}")
endif()

string(FIND "${particle_log}" "VFX transparent particle order: effects=1 bands=2" particle_order)
if(particle_order EQUAL -1)
    message(FATAL_ERROR "hbg_vfx_particle_sort: particle ordering log missing\n${particle_log}")
endif()

if(NOT EXISTS "${effect_output}" OR NOT EXISTS "${HBG_OUTPUT}")
    message(FATAL_ERROR "hbg_vfx_particle_sort: screenshot was not written")
endif()

execute_process(
    COMMAND "${HBG_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/compare_png.py"
            "${effect_output}" "${HBG_OUTPUT}" 1000000 0 1
    RESULT_VARIABLE order_compare
    OUTPUT_VARIABLE order_output)
if(NOT order_compare EQUAL 0)
    message(FATAL_ERROR
            "hbg_vfx_particle_sort: particle ordering did not change pixels\n${order_output}")
endif()
