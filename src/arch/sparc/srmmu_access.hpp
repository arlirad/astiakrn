#pragma once

#include <astia/arch/page_flags.hpp>
#include <astia/common.hpp>

// SRMMU PTE access-permission field, bits [4:2] of a page-table entry:
// {no-read, execute, write}.  The field is interpreted per privilege
// (SPARC V8 reference MMU; QEMU target/sparc/mmu_helper.c access_table and
// perm_table):
//
//   ACC  user            supervisor
//   0    read            read
//   1    read/write      read/write
//   2    read/execute    read/execute
//   3    read/write/exec read/write/exec
//   4    execute         execute
//   5    read            read/write
//   6    none            read/execute
//   7    none            read/write/exec
//
// Only ACC=6 and ACC=7 deny ring 3 completely.  ACC=5 sets no-read but still
// permits a user load, and ACC=6 has no write permission even for the
// supervisor - so writable kernel memory must be ACC=7.
namespace astia::arch::sparc {
    inline constexpr u32 access_write   = 1u << 0;
    inline constexpr u32 access_execute = 1u << 1;
    inline constexpr u32 access_no_read = 1u << 2;

    /// Supervisor read/write/execute, user none.
    inline constexpr u32 access_supervisor_read_write_execute =
        access_no_read | access_execute | access_write;

    /// Supervisor read/execute, user none (no supervisor write).
    inline constexpr u32 access_supervisor_read_execute = access_no_read | access_execute;

    /// Translate arch-neutral page flags into the SRMMU access field.
    constexpr u32 access_for(page_flags flags) {
        if (has_flag(flags, page_flags::user)) {
            u32 access = 0;

            if (has_flag(flags, page_flags::writable))
                access |= access_write;

            if (!has_flag(flags, page_flags::no_execute))
                access |= access_execute;

            return access;
        }

        // Kernel mapping: deny ring 3.  A writable page has to use ACC=7
        // because ACC=6 is read/execute-only for the supervisor as well.
        if (has_flag(flags, page_flags::writable))
            return access_supervisor_read_write_execute;

        // Read-only kernel mappings take ACC=6: user none, supervisor
        // read/execute.  (The SRMMU has no encoding for supervisor
        // read-only without execute and without user access.)
        return access_supervisor_read_execute;
    }

    /// Ring-3 accessibility of an access field: only ACC=6 and ACC=7 deny
    /// user mode.  Mirrors page_map's user_accessible() predicate.
    constexpr bool user_accessible(u32 access) {
        return access != access_supervisor_read_execute &&
               access != access_supervisor_read_write_execute;
    }
} // namespace astia::arch::sparc
