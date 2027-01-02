set(_gfx_sources
        device.cpp
        gfx_file.cpp
        vblank_timer.cpp
)

if (ARCH STREQUAL "x86_64")
    list(APPEND _gfx_sources
            amdgpu/amdgpu.cpp
            i915/i915_cmd.cpp
            i915/i915.cpp
            virtio_gpu.cpp)
    set(_astia_gfx_backend i915/i915.cpp)
elseif (ARCH STREQUAL "aarch64" OR ARCH STREQUAL "ppc" OR ARCH STREQUAL "sparc64")
    # No GPU probes on these ports yet: the stub returns no device.
    list(APPEND _gfx_sources
            aarch64_stub.cpp)
    set(_astia_gfx_backend aarch64_stub.cpp)
elseif (ARCH STREQUAL "sparc")
    list(APPEND _gfx_sources
            stub.cpp)
    set(_astia_gfx_backend stub.cpp)
elseif (ARCH STREQUAL "mips" OR ARCH STREQUAL "mips64")
    list(APPEND _gfx_sources
            mips_stub.cpp)
    set(_astia_gfx_backend mips_stub.cpp)
elseif (ARCH STREQUAL "i686")
    list(APPEND _gfx_sources
            i686_stub.cpp)
    set(_astia_gfx_backend i686_stub.cpp)
elseif (ARCH STREQUAL "mips")
    list(APPEND _gfx_sources
            mips_stub.cpp)
    set(_astia_gfx_backend mips_stub.cpp)
elseif (ARCH STREQUAL "armv7")
    list(APPEND _gfx_sources
            armv7_stub.cpp
            boot_linear.cpp)
    set(_astia_gfx_backend armv7_stub.cpp)
elseif (ARCH STREQUAL "ppc64")
    list(APPEND _gfx_sources
            ppc64_stub.cpp)
    set(_astia_gfx_backend ppc64_stub.cpp)
elseif (ARCH STREQUAL "ppc")
    list(APPEND _gfx_sources
            ppc_stub.cpp)
    set(_astia_gfx_backend ppc_stub.cpp)
elseif (ARCH STREQUAL "ppc64")
    list(APPEND _gfx_sources
            ppc64_stub.cpp)
    set(_astia_gfx_backend ppc64_stub.cpp)
elseif (ARCH STREQUAL "riscv64")
    list(APPEND _gfx_sources
            riscv64_stub.cpp)
    set(_astia_gfx_backend riscv64_stub.cpp)
endif ()

# Every port must select a backend.  A merge that drops a branch is otherwise
# invisible until that arch links; astiakrn#504 lost the ppc64 stub this way.
if (NOT _astia_gfx_backend)
    message(FATAL_ERROR "gfx: no backend selected for ARCH=${ARCH} (astiakrn#504)")
endif ()
if (NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_gfx_backend})
    message(FATAL_ERROR
            "gfx: backend ${_astia_gfx_backend} for ARCH=${ARCH} is missing (astiakrn#504)")
endif ()

add_library(gfx STATIC ${_gfx_sources})

target_include_directories(gfx PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(gfx PUBLIC libcore mm hw log fs)
