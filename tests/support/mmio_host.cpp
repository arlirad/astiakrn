namespace astia::arch {
    /// Host-side mmio tests never own PAT; the framebuffer helpers must take
    /// the strict device-mapping path.
    bool write_combining_supported() {
        return false;
    }
} // namespace astia::arch
