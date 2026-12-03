if(NOT DEFINED HBG_EXE OR NOT DEFINED HBG_BACKEND OR NOT DEFINED HBG_ASSET OR
   NOT DEFINED HBG_GRAPH OR NOT DEFINED HBG_WORKDIR OR NOT DEFINED HBG_BOUNDS_MIN OR
   NOT DEFINED HBG_BOUNDS_MAX)
    message(FATAL_ERROR "hbg_vfx_bounds_asset: missing required variables")
endif()
if(NOT EXISTS "${HBG_EXE}" OR NOT EXISTS "${HBG_ASSET}" OR NOT EXISTS "${HBG_GRAPH}")
    message(FATAL_ERROR "hbg_vfx_bounds_asset: input path is missing")
endif()

execute_process(
    COMMAND "${HBG_EXE}" "--backend=${HBG_BACKEND}"
            "--vfx-reference=${HBG_ASSET}"
            "--vfx-reference-graph=${HBG_GRAPH}"
            "--no-vsync" "--width=64" "--height=64"
    WORKING_DIRECTORY "${HBG_WORKDIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE log
    ERROR_VARIABLE error)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "hbg_vfx_bounds_asset: reference failed (${result})\n${log}\n${error}")
endif()

string(FIND "${log}"
       "vfx reference automatic bounds: valid=true min=${HBG_BOUNDS_MIN} max=${HBG_BOUNDS_MAX}"
       bounds_match)
if(bounds_match EQUAL -1)
    message(FATAL_ERROR
            "hbg_vfx_bounds_asset: expected min=${HBG_BOUNDS_MIN} max=${HBG_BOUNDS_MAX}\n${log}")
endif()
