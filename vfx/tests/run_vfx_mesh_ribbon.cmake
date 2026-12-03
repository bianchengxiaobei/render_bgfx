if(NOT DEFINED HBG_EXE OR NOT DEFINED HBG_BACKEND OR NOT DEFINED HBG_OUTPUT OR
   NOT DEFINED HBG_WORKDIR OR NOT DEFINED HBG_PYTHON)
    message(FATAL_ERROR "hbg_vfx_mesh_ribbon: missing required variables")
endif()

set(scene "${CMAKE_CURRENT_LIST_DIR}/assets/vfx_mesh_ribbon.gltf")
set(off_output "${HBG_OUTPUT}.off.png")
file(REMOVE "${off_output}" "${HBG_OUTPUT}")

execute_process(
    COMMAND "${HBG_EXE}" "--backend=${HBG_BACKEND}" "--render-test=${scene}" "--no-vfx"
            "--frames=30" "--width=640" "--height=360" "--no-vsync"
            "--screenshot=${off_output}"
    WORKING_DIRECTORY "${HBG_WORKDIR}"
    RESULT_VARIABLE off_result
    OUTPUT_VARIABLE off_log
    ERROR_VARIABLE off_error)
if(NOT off_result EQUAL 0)
    message(FATAL_ERROR "hbg_vfx_mesh_ribbon: VFX-off render failed (${off_result})\n${off_log}\n${off_error}")
endif()

execute_process(
    COMMAND "${HBG_EXE}" "--backend=${HBG_BACKEND}" "--render-test=${scene}" "--vfx-test"
            "--frames=30" "--width=640" "--height=360" "--no-vsync"
            "--screenshot=${HBG_OUTPUT}"
    WORKING_DIRECTORY "${HBG_WORKDIR}"
    RESULT_VARIABLE on_result
    OUTPUT_VARIABLE on_log
    ERROR_VARIABLE on_error)
if(NOT on_result EQUAL 0)
    message(FATAL_ERROR "hbg_vfx_mesh_ribbon: VFX render failed (${on_result})\n${on_log}\n${on_error}")
endif()

string(FIND "${on_log}" "active effects=4" active_effects)
if(active_effects EQUAL -1)
    message(FATAL_ERROR "hbg_vfx_mesh_ribbon: expected four active effects\n${on_log}")
endif()

if(NOT EXISTS "${off_output}" OR NOT EXISTS "${HBG_OUTPUT}")
    message(FATAL_ERROR "hbg_vfx_mesh_ribbon: screenshot was not written")
endif()

execute_process(
    COMMAND "${HBG_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/compare_png.py"
            "${off_output}" "${HBG_OUTPUT}" 1000000 0 1
    RESULT_VARIABLE diff_result
    OUTPUT_VARIABLE diff_output)
if(NOT diff_result EQUAL 0)
    message(FATAL_ERROR
            "hbg_vfx_mesh_ribbon: mesh/ribbon output did not change pixels\n${diff_output}")
endif()

execute_process(
    COMMAND "${HBG_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/check_green.py" "${HBG_OUTPUT}" 500
    RESULT_VARIABLE green_result
    OUTPUT_VARIABLE green_output)
if(NOT green_result EQUAL 0)
    message(FATAL_ERROR
            "hbg_vfx_mesh_ribbon: external mesh output was not visible\n${green_output}")
endif()

execute_process(
    COMMAND "${HBG_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/check_orange.py" "${HBG_OUTPUT}" 100
    RESULT_VARIABLE orange_result
    OUTPUT_VARIABLE orange_output)
if(NOT orange_result EQUAL 0)
    message(FATAL_ERROR
            "hbg_vfx_mesh_ribbon: ribbon output was not visible\n${orange_output}")
endif()

execute_process(
    COMMAND "${HBG_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/check_magenta.py" "${HBG_OUTPUT}" 50
    RESULT_VARIABLE magenta_result
    OUTPUT_VARIABLE magenta_output)
if(NOT magenta_result EQUAL 0)
    message(FATAL_ERROR
            "hbg_vfx_mesh_ribbon: multi-segment ribbon output was not visible\n${magenta_output}")
endif()
