#pragma once

/*
 * Scatter/gather capacity, shared by the kernel ABI and its policy layer.
 *
 * This lives in its own header because both the syscall ABI
 * (<astia/api/aio.h>) and <astia/resource_limits.hpp> need the value, and
 * the policy header is included from C++ that must not pull the whole ABI
 * (its enum names collide with host libc macros in the host-side tests).
 */

/* Largest readv/writev entry list one submission may carry. */
enum { ASTIA_IOV_MAX = 128 };
