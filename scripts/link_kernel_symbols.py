#!/usr/bin/env python3
import subprocess
import sys


PLACEHOLDER = 4096
MAX_PASSES = 3


def fail(message):
    raise SystemExit(message)


def target_argument(arguments):
    for index in range(len(arguments) - 1, 0, -1):
        if arguments[index - 1] == "-o":
            return arguments[index]
    fail("kernel link is missing -o <target>")


def measure(generator, target):
    result = subprocess.run([sys.executable, generator, "--measure", target],
                            capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise SystemExit(result.returncode)
    fields = dict(field.split("=", 1)
                  for field in result.stdout.split() if "=" in field)
    try:
        return int(fields["required"]), int(fields["reservation"])
    except (KeyError, ValueError):
        fail("unexpected --measure output: " + result.stdout.strip())


def link(compiler, arguments, reservation):
    command = [compiler]
    command.extend(arguments)
    command.append("-Wl,--defsym=__kernel_symbol_reservation={}".format(
        reservation))
    result = subprocess.run(command)
    if result.returncode != 0:
        raise SystemExit(result.returncode)


def main():
    if len(sys.argv) < 4:
        fail("usage: link_kernel_symbols.py <compiler> <generator> "
             "<link arguments...>")
    compiler, generator = sys.argv[1], sys.argv[2]
    arguments = sys.argv[3:]
    target = target_argument(arguments)
    reservation = None
    for attempt in range(MAX_PASSES):
        link(compiler, arguments,
             PLACEHOLDER if reservation is None else reservation)
        required, next_reservation = measure(generator, target)
        if reservation is not None and required <= reservation:
            return
        if next_reservation == reservation:
            fail(".kernel_symbols section is too small: {} bytes are needed "
                 "after {} link(s), the linker reserves {}. Grow the "
                 "reservation in cmake/linker/virt-x86_64.ld.".format(
                     required, attempt + 1, reservation))
        reservation = next_reservation
    fail(".kernel_symbols section is too small: {} bytes are still needed "
         "after {} links, the linker reserves {}. Grow the reservation in "
         "cmake/linker/virt-x86_64.ld.".format(required, MAX_PASSES,
                                               reservation))


if __name__ == "__main__":
    main()
