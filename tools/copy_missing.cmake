# Copies the *.lua files of SRC into DST, only those not there yet (cmake -DSRC=.. -DDST=.. -P).
# Used after each build for menus\ (CMakeLists.txt): the copies next to red_two.exe are the ones
# the game runs and the player edits, so a build never overwrites them. A file turned off there
# by renaming it to _<name>.lua is not copied again either.
# -DPATTERN=<glob> copies other files the same way (default *.lua; aceloader\ uses *).
# -DRECURSE=ON takes the subfolders too, keeping their layout (leveleditor\).
if(NOT PATTERN)
    set(PATTERN "*.lua")
endif()
if(RECURSE)
    file(GLOB_RECURSE _files RELATIVE "${SRC}" "${SRC}/${PATTERN}")
else()
    file(GLOB _files RELATIVE "${SRC}" "${SRC}/${PATTERN}")
endif()
file(MAKE_DIRECTORY "${DST}")
foreach(_f IN LISTS _files)
    get_filename_component(_dir "${_f}" DIRECTORY)
    get_filename_component(_name "${_f}" NAME)
    if(_dir)
        set(_off "${DST}/${_dir}/_${_name}")
    else()
        set(_off "${DST}/_${_name}")
    endif()
    if(NOT EXISTS "${DST}/${_f}" AND NOT EXISTS "${_off}")
        file(COPY "${SRC}/${_f}" DESTINATION "${DST}/${_dir}")
        message(STATUS "${_f} copied next to red_two (${DST})")
    endif()
endforeach()
