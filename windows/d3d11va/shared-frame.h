// One slot per decoder. Only the worker selects the file, slot and length.
// x86-64, little endian. Byte 0: cookie, byte 8: sequence, byte 4096: Y + UV.
#pragma once
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

struct SharedFrame {
    static constexpr unsigned slots = 4, stride = 32u << 20, offset = 4096;
    static constexpr uint32_t request = 0x80000000u, offer = 0x50475300u;
    int file = -1;
    unsigned index = 0, length = 0;
    uint8_t *base = nullptr;

    SharedFrame() = default;
    SharedFrame(const SharedFrame &) = delete;
    SharedFrame &operator=(const SharedFrame &) = delete;
    ~SharedFrame() { reset(); }

    void reset() {
        if (base) {
            memset(base, 0, length);
            munmap(base, length);
            base = nullptr;
        }
        if (file >= 0) {
            close(file); // releases the OFD lock after the wipe
            file = -1;
        }
    }

    bool claim(const char *path, unsigned bytes, uint64_t cookie) {
        if (!path || !cookie || !bytes || bytes > stride - offset || file >= 0)
            return false;
        file = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (file < 0)
            return false;
        struct stat st = {};
        if (!fstat(file, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
            !(st.st_mode & 0007) && st.st_size == slots * stride) {
            for (index = 0; index < slots; ++index) {
                struct flock lock = {};
                lock.l_type = F_WRLCK;
                lock.l_whence = SEEK_SET;
                lock.l_start = stride * index;
                lock.l_len = stride;
                if (fcntl(file, F_OFD_SETLK, &lock))
                    continue;
                length = offset + bytes;
                if (posix_fallocate(file, lock.l_start, length))
                    break;
                void *ptr = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, file,
                                 lock.l_start);
                if (ptr == MAP_FAILED)
                    break;
                base = static_cast<uint8_t *>(ptr);
                memset(base, 0, length); // includes any padding outside the coded rectangle
                __atomic_store_n((uint64_t *)base, cookie, __ATOMIC_RELEASE);
                return true;
            }
        }
        reset();
        return false;
    }

    uint8_t *pixels() const { return base + offset; }
    void publish(uint32_t sequence) {
        __atomic_store_n((uint32_t *)(base + 8), sequence, __ATOMIC_RELEASE);
    }
};
