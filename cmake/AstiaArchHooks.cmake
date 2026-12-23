# Per-architecture hook guards.
#
# A port is wired in through several independent lists: the user-layout
# policy header, the gfx backend source and the tty font blob.  A merge or a
# rebase that drops one of those branches is invisible until that arch is
# built - which is exactly how astiakrn#504 happened (a ppc64 user-layout
# branch, font object and gfx stub silently disappeared).  These checks run
# at configure time for the selected ARCH so a missing hook fails here, not
# days later on the arch's CI job.
#
# The gfx and font guards live next to their lists (src/gfx/CMakeLists.txt,
# src/dev/CMakeLists.txt); this file owns the user-layout probe because that
# hook is a header-only policy with no CMake list of its own.

include(CheckCXXSourceCompiles)

# --- user-layout policy ----------------------------------------------------
# include/astia/arch/user_layout.hpp selects <astia/arch/${ARCH}/...> and
# aliases it as astia::arch::user_layout_policy.  Compile a probe against the
# port overlay: a missing branch is an #error, and a policy that lost its
# constants fails the static_assert.
set(_astia_try_compile_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# The port overlay must come first, exactly like include_directories(BEFORE):
# several ports (mips, mips64, ppc, riscv*) shadow the generic
# <astia/arch/user_layout.hpp>, which has no branch for them.
set(_astia_saved_required_includes "${CMAKE_REQUIRED_INCLUDES}")
set(CMAKE_REQUIRED_INCLUDES
        ${ASTIA_ARCH_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include)

set(_astia_user_layout_probe "ASTIA_USER_LAYOUT_HOOK_${ARCH}")
check_cxx_source_compiles([=[
#include <astia/arch/user_layout.hpp>

constexpr auto astia_probe_image_base =
    astia::arch::user_layout_policy::image_base;
constexpr auto astia_probe_address_bits =
    astia::arch::user_layout_policy::virtual_address_bits;

static_assert(astia_probe_address_bits > 0,
              "user_layout_policy has no virtual address width");

int main() {
    return static_cast<int>(astia_probe_image_base & 0);
}
]=] ${_astia_user_layout_probe})

set(CMAKE_REQUIRED_INCLUDES "${_astia_saved_required_includes}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_astia_try_compile_type}")

if (NOT ${_astia_user_layout_probe})
    message(FATAL_ERROR
            "arch hook missing: include/arch/${ARCH}/astia/arch/user_layout.hpp "
            "does not provide a usable astia::arch::user_layout_policy "
            "(astiakrn#504)")
endif ()
