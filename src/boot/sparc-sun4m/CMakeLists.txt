# SPARC V8 bring-up stage.  The image is deliberately self-contained: it
# links the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_sparc_bringup
        console.cpp
        early_main.cpp
        exception.cpp
        handoff.cpp
        irq.cpp
)

target_include_directories(astia_sparc_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sparc-sun4m
)

target_link_libraries(astia_sparc_bringup PRIVATE arch_sparc plat_sparc_sun4m libcore)

target_compile_options(astia_sparc_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_sparc_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "--gc-sections"
)

set_target_properties(astia_sparc_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
