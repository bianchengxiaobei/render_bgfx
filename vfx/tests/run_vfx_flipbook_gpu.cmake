if(NOT DEFINED HBG_EXE OR NOT EXISTS "${HBG_EXE}")
    message(FATAL_ERROR "hbg_vfx_flipbook_gpu: HBG_EXE is missing: ${HBG_EXE}")
endif()
if(NOT DEFINED HBG_BACKEND OR NOT DEFINED HBG_SCENE OR NOT DEFINED HBG_GOLDEN OR
   NOT DEFINED HBG_OUTPUT_DIR OR NOT DEFINED HBG_WORKDIR OR NOT DEFINED HBG_PYTHON)
    message(FATAL_ERROR "hbg_vfx_flipbook_gpu: missing required variables")
endif()

file(MAKE_DIRECTORY "${HBG_OUTPUT_DIR}")
set(early_output "${HBG_OUTPUT_DIR}/vfx_flipbook_gpu_early_${HBG_BACKEND}.png")
set(late_output "${HBG_OUTPUT_DIR}/vfx_flipbook_gpu_late_${HBG_BACKEND}.png")
file(REMOVE "${early_output}" "${late_output}")

foreach(frames IN ITEMS 1 30)
    if(frames EQUAL 1)
        set(output "${early_output}")
    else()
        set(output "${late_output}")
    endif()
    execute_process(
        COMMAND "${HBG_EXE}" "--backend=${HBG_BACKEND}" "--render-test=${HBG_SCENE}" "--vfx-test"
                "--frames=${frames}" "--width=640" "--height=360" "--no-vsync" "--screenshot=${output}"
        WORKING_DIRECTORY "${HBG_WORKDIR}"
        RESULT_VARIABLE render_result
        OUTPUT_VARIABLE render_log
        ERROR_VARIABLE render_error)
    if(NOT render_result EQUAL 0)
        message(FATAL_ERROR "hbg_vfx_flipbook_gpu: ${HBG_BACKEND} frame ${frames} render failed (${render_result})\n${render_log}\n${render_error}")
    endif()
    if(NOT EXISTS "${output}")
        message(FATAL_ERROR "hbg_vfx_flipbook_gpu: screenshot was not written: ${output}")
    endif()
endforeach()

execute_process(
    COMMAND "${HBG_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/compare_png.py"
            "${HBG_GOLDEN}" "${late_output}" 4 1
    RESULT_VARIABLE golden_result
    OUTPUT_VARIABLE golden_output)
if(NOT golden_result EQUAL 0)
    message(FATAL_ERROR "hbg_vfx_flipbook_gpu: ${HBG_BACKEND} late frame differs from golden\n${golden_output}")
endif()

execute_process(
    COMMAND "${HBG_PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/compare_png.py"
            "${early_output}" "${late_output}" 1000000 0 1
    RESULT_VARIABLE motion_result
    OUTPUT_VARIABLE motion_output)
if(NOT motion_result EQUAL 0)
    message(FATAL_ERROR "hbg_vfx_flipbook_gpu: ${HBG_BACKEND} flipbook did not advance between frame 1 and 30\n${motion_output}")
endif()

message(STATUS "VFX flipbook GPU: ${golden_output}; animation: ${motion_output}")
