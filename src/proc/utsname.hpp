#pragma once

#include <astia/api/syscalls.h>
#include <astia/common.hpp>
#include <astia/sysvars.hpp>

namespace astia::proc {
    /// Kernel hostname storage, registered as "proc.hostname".
    sysvars::string& hostname_cell();

    template <usz Capacity>
    inline void copy_utsname_field(char (&field)[Capacity], const char* value) {
        if (value == nullptr)
            return;

        for (usz i = 0; i + 1 < Capacity && value[i] != '\0'; ++i) {
            field[i] = value[i];
        }
    }

    inline void copy_hostname(char (&field)[65]) {
        const auto snapshot = hostname_cell().read();
        if (!snapshot)
            return;

        const usz count =
            snapshot->length < sizeof field - 1 ? snapshot->length : sizeof field - 1;

        for (usz i = 0; i < count; ++i) {
            field[i] = snapshot->bytes[i];
        }
    }

    inline bool fill_utsname(astia_utsname& output, const char* release,
                             const char* version, const char* machine) {
        output = astia_utsname{};

        if (machine == nullptr)
            return false;

        copy_utsname_field(output.sysname, "Astia");
        copy_hostname(output.nodename);
        copy_utsname_field(output.release, release);
        copy_utsname_field(output.version, version);
        copy_utsname_field(output.machine, machine);

        return true;
    }
} // namespace astia::proc
