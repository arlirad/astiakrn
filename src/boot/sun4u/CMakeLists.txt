# The `sun4u` boot tree is the SPARC V9 (UltraSPARC) bring-up stage.  The root
# carries no sources of its own: the stage lives under arch/<arch>/.
if (ARCH STREQUAL "sparc64")
    add_subdirectory(arch/sparc64)
else ()
    message(FATAL_ERROR "No sun4u boot port for ARCH=${ARCH}")
endif ()
