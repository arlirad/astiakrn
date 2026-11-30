// Freestanding string primitives for the UKI stub.
//
// The stub links with /nodefaultlib, so the compiler-emitted calls for
// aggregate copies and zeroing have to resolve here.

extern "C" {
void* memset(void* destination, int value, unsigned long long count) {
    auto* bytes = static_cast<unsigned char*>(destination);

    for (unsigned long long i = 0; i < count; ++i) {
        bytes[i] = static_cast<unsigned char>(value);
    }

    return destination;
}

void* memcpy(void* destination, const void* source, unsigned long long count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    for (unsigned long long i = 0; i < count; ++i) {
        to[i] = from[i];
    }

    return destination;
}

void* memmove(void* destination, const void* source, unsigned long long count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    if (to < from) {
        for (unsigned long long i = 0; i < count; ++i) {
            to[i] = from[i];
        }
    }
    else if (to > from) {
        for (unsigned long long i = count; i != 0; --i) {
            to[i - 1] = from[i - 1];
        }
    }

    return destination;
}
} // extern "C"
