# Also loaded by the standalone SDL3 build, whose assertions include source filenames.
include(CheckCompilerFlag)
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    string(REPLACE "/" "\\" source_path "${CMAKE_SOURCE_DIR}")
    set(trim_flag "/d1trimfile:${source_path}")
    check_compiler_flag(C "${trim_flag}" EMUGBDS_C_HAS_TRIMFILE)
    if(EMUGBDS_C_HAS_TRIMFILE)
        # Visual Studio applies C/C++ options together in targets that contain both languages.
        add_compile_options("$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:${trim_flag}>")
    endif()
endif()
