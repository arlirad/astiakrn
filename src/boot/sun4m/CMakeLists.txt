# The `sun4m` boot tree is the SPARCstation-5 (SPARC V8) early-boot stage.
# The root carries no sources of its own: the stage lives under arch/<arch>/.
if (ARCH STREQUAL "sparc")
    add_subdirectory(arch/sparc)
else ()
    message(FATAL_ERROR "No sun4m boot port for ARCH=${ARCH}")
endif ()
