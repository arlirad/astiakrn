#include <astia/dev/device_file.hpp>
#include <astia/mm/share.hpp>
#include <astia/module.hpp>

namespace astia::dev {
    mm::shptr<device_file> make_device_file(const mm::shptr<device>& device,
                                            module::image_id         image) {
        auto file = mm::share<device_file>(device);
        if (!file)
            return {};

        // A missing image reference is fatal: fail closed rather than hand
        // back a file whose destructor and vtable can outlive the image.
        void* image_hold = module::hold_image(image);
        if (image_hold == nullptr)
            return {};

        file->image_hold_    = image_hold;
        file->image_release_ = &module::release_image;

        return file;
    }

    mm::shptr<device_file> make_device_file(const mm::shptr<device>& device) {
        return make_device_file(device, module::current_image());
    }
} // namespace astia::dev
