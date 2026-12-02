# Resolve a kernel executable in both supported build layouts: a standalone
# kernel build puts it under <build>/src, while the repository overlay builds
# the kernel as <build>/kernel.
astia_kernel_image() {
    build_dir=$1
    image=$2
    for candidate in "$build_dir/src/$image" "$build_dir/kernel/src/$image"; do
        if [ -f "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    printf '%s\n' "$build_dir/src/$image"
}
