#include <astia/dev/device_file.hpp>
#include <astia/mm/share.hpp>
#include <astia/module.hpp>

namespace astia::dev {
    mm::shptr<device_file> make_device_file(const mm::shptr<device>& device,
                                            hw::owner_id             owner) {
        auto file = mm::share<device_file>(device);

        if (!file)
            return {};

        // A driver callback does not run under the module entrypoint, so
        // hold_image() cannot resolve it; the registry records the owner on the
        // driver and the callback passes it in.  An unspecified owner keeps the
        // entrypoint behaviour for callers that are inside module context.
        void* image_hold = owner.token == 0 ? module::hold_image()
                                            : module::hold_owner_image(owner.token);

        // The factory is the module-driver entry point: fail closed rather
        // than hand back a file whose destructor and vtable can outlive the
        // image.
        if (image_hold == nullptr)
            return {};

        file->image_hold_    = image_hold;
        file->image_release_ = &module::release_image;

        return file;
    }
} // namespace astia::dev
