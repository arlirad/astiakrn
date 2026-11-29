// A position-independent executable with no dynamic relocations.  The host
// exec tests run the load path without an active user page table, so the
// loader must not touch user virtual addresses directly; this fixture keeps
// the image free of R_X86_64_RELATIVE relocations.
int plain_entry(void) {
    return 7;
}
