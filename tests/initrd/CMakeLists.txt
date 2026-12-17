# The raw newc initrd fixture shared by the compression steps and the blob
# embeds.
#
# It lives in its own directory on purpose: the Unix Makefiles generator
# copies a custom command's rule into every target in the SAME directory that
# depends on its output, and each target is driven by its own recursive make.
# The newc archive is not byte-reproducible (cpio records inode and mtime), so
# concurrent re-packs made the gzip/zstd fixtures disagree with the embedded
# raw blob (astiakrn#420).  Consumers elsewhere keep the file in DEPENDS for
# timestamp tracking and add the producing target for ordering.

add_custom_command(
        OUTPUT ${_fix_dir}/initrd_newc.cpio
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}
        COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${ASTIA_KERNEL_SOURCE_DIR}/tests/make_cpio_initrd.sh newc
                ${_fix_dir}/initrd_newc.cpio
        DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/tests/make_cpio_initrd.sh
        COMMENT "Building newc initrd fixture"
)
astia_add_fixture_producer(astia_fixture_initrd_newc ${_fix_dir}/initrd_newc.cpio)
