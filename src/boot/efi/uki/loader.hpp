#pragma once

#include "efi.hpp"

namespace astia::uki {
    /// Load the embedded kernel and initrd, hand firmware state over to the
    /// kernel and jump to its EFI entry point.  Returns false when the image
    /// is malformed or firmware refuses to leave boot services; on success
    /// this does not return.
    bool boot_kernel(efi::handle image, efi::system_table* system_table);
} // namespace astia::uki
