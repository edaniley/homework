# hw_add_build_info(<target>...)
# Embeds the build information JSON (.buildinfo section) into each shipped image and
# refreshes it after every link, i.e. only when the image itself was rebuilt.

if(NOT TARGET BuildInfo)
    add_library(BuildInfo OBJECT ${PROJECT_SOURCE_DIR}/src/buildinfo/BuildInfo.cpp)
    set_target_properties(BuildInfo PROPERTIES POSITION_INDEPENDENT_CODE TRUE)
endif()

function(hw_add_build_info)
    foreach(target ${ARGN})
        get_target_property(type ${target} TYPE)
        set(kind elf)
        if(type STREQUAL "STATIC_LIBRARY")
            set(kind archive)
        endif()
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:BuildInfo>)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                -DIMAGE=$<TARGET_FILE:${target}> -DKIND=${kind}
                -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR} -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
                -DOBJCOPY=${CMAKE_OBJCOPY} -DAR=${CMAKE_AR}
                -P ${PROJECT_SOURCE_DIR}/cmakeModules/StampBuildInfo.cmake
            COMMENT "Stamping build info into ${target}"
            VERBATIM)
    endforeach()
endfunction()
