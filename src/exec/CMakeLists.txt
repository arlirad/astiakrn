add_subdirectory(elf)

# The process-image transaction defines process members and needs process
# internals, so it stays in the proc library.  The directory keeps the exec
# subsystem in one place; the ELF loader is a separate library because module
# loading uses it too.
target_sources(proc PRIVATE
        exec.cpp
        exec_executor.cpp
        exec_hooks.cpp)
