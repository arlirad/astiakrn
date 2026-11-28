#pragma once

#include <astia/api/netif.h>
#include <astia/common.hpp>

namespace astia::net {
    /// True for the fixed interface requests understood by the AIO ioctl
    /// fence.  The legacy path and the netlink control socket share the same
    /// net::control operations.
    bool is_legacy_ioctl(u64 request);

    /// Direction of a legacy request's payload.  The `ifreq` name travels in
    /// every request, so the payload is always copied in; GET requests also
    /// copy the result out.
    bool legacy_ioctl_input(u64 request);
    bool legacy_ioctl_output(u64 request);

    /// True for the requests that mutate interface state.
    bool legacy_ioctl_change(u64 request);

    /// Apply one already-copied request.  Returns 0 or a negative errno.
    long legacy_ioctl(u64 request, astia_ifreq& value);
} // namespace astia::net
