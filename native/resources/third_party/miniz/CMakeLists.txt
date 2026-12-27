cmake_minimum_required(VERSION 3.24)

project(leonidaradio_miniz LANGUAGES C)

add_library(miniz STATIC
    miniz.c
    miniz_tdef.c
    miniz_tinfl.c
    miniz_zip.c
)

target_include_directories(miniz
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

set_target_properties(miniz PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
    target_compile_definitions(miniz PRIVATE
        _CRT_SECURE_NO_WARNINGS
        MINIZ_STATIC_DEFINE
    )
endif()
