if(NOT DEFINED HBG_EXE OR NOT DEFINED HBG_BACKEND OR NOT DEFINED HBG_SCENE OR NOT DEFINED HBG_GOLDEN OR
   NOT DEFINED HBG_OUTPUT OR NOT DEFINED HBG_WORKDIR OR NOT DEFINED HBG_PYTHON)
    message(FATAL_ERROR "hbg_sg_golden: missing required variables")
endif()
if(NOT DEFINED HBG_FRAMES)
    set(HBG_FRAMES 12)
endif()
if(NOT DEFINED HBG_LIT_MODE)
    set(HBG_LIT_MODE forward)
endif()

execute_process(
    COMMAND "${HBG_EXE}" "--backend=${HBG_BACKEND}" "--render-test=${HBG_SCENE}"
            "--lit-shader-mode=${HBG_LIT_MODE}" "--frames=${HBG_FRAMES}" "--width=640"
            "--height=360" "--no-vsync" "--screenshot=${HBG_OUTPUT}"
    WORKING_DIRECTORY "${HBG_WORKDIR}"
    RESULT_VARIABLE render_result
    OUTPUT_VARIABLE render_output
    ERROR_VARIABLE render_error)
if(NOT render_result EQUAL 0)
    message(FATAL_ERROR "hbg_sg_golden: render failed (${render_result})\n${render_output}\n${render_error}")
endif()
if(NOT EXISTS "${HBG_OUTPUT}")
    message(FATAL_ERROR "hbg_sg_golden: screenshot was not written: ${HBG_OUTPUT}")
endif()

execute_process(
    COMMAND "${HBG_PYTHON}" ${HBG_PYTHON_ARGS}
            "${CMAKE_CURRENT_LIST_DIR}/../vfx/tests/compare_png.py"
            "${HBG_GOLDEN}" "${HBG_OUTPUT}" 0 0
    RESULT_VARIABLE compare_result
    OUTPUT_VARIABLE compare_output)
if(NOT compare_result EQUAL 0)
    message(FATAL_ERROR "hbg_sg_golden: ${HBG_BACKEND} screenshot differs from ${HBG_GOLDEN}\n${compare_output}")
endif()
