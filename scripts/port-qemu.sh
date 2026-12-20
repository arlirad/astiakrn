# Per-port QEMU recipe loader for the smoke scripts.
#
#   . "$root/scripts/port-qemu.sh"
#   port_qemu_load i686-pc || die "no QEMU recipe for i686-pc"
#   PORT_QEMU="${QEMU:-$PORT_QEMU}"
#   PORT_TIMEOUT="${ASTIA_I686_TIMEOUT:-$PORT_QEMU_TIMEOUT}"
#
# Reads cmake/port-qemu.conf - the same file cmake/port-qemu.cmake feeds to the
# boot tests - so a port's QEMU binary, memory, timeout and machine arguments
# have one definition.  Sets PORT_QEMU, PORT_QEMU_MEMORY, PORT_QEMU_TIMEOUT and
# PORT_QEMU_MACHINE (machine arguments, possibly empty).
port_qemu_load() {
    _pq_port=$1
    _pq_conf=${ASTIA_PORT_QEMU_CONF:-}

    # The caller's own directory is $0, so its parent is the tree root; also
    # try the working directory (kernel tree or superproject root) for a
    # loader sourced from elsewhere.  Callers must still check the result:
    # nothing is silently defaulted.
    for _pq_candidate in \
        "$_pq_conf" \
        "$(dirname -- "$0")/../cmake/port-qemu.conf" \
        "$PWD/cmake/port-qemu.conf" \
        "$PWD/kernel/cmake/port-qemu.conf"; do
        if [ -n "$_pq_candidate" ] && [ -f "$_pq_candidate" ]; then
            _pq_conf=$_pq_candidate

            break
        fi
    done

    if [ ! -f "$_pq_conf" ]; then
        return 1
    fi

    PORT_QEMU=
    PORT_QEMU_MEMORY=
    PORT_QEMU_TIMEOUT=
    PORT_QEMU_MACHINE=

    while IFS='|' read -r _pq_name _pq_qemu _pq_memory _pq_timeout _pq_machine; do
        case $_pq_name in
        '' | '#'*) continue ;;
        esac

        if [ "$_pq_name" != "$_pq_port" ]; then
            continue
        fi

        PORT_QEMU=$_pq_qemu
        PORT_QEMU_MEMORY=$_pq_memory
        PORT_QEMU_TIMEOUT=$_pq_timeout
        PORT_QEMU_MACHINE=$_pq_machine

        return 0
    done <"$_pq_conf"

    return 1
}
