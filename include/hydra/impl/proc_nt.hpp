#pragma once

#include <hydra/impl/proc.hpp>

#include <hydra/nt/hnd.hpp>
#include <hydra/nt/err.hpp>

#include <hydra/mod.hpp>

#include <string>
#include <type_traits>

namespace hy {
    struct pid_t {
        union {
            mutable HANDLE nt;
            DWORD win32;
        };

        explicit pid_t() { nt = nullptr; }

        template <typename T> requires std::is_same_v<HANDLE, T> || std::is_same_v<DWORD, T>
        explicit pid_t(const T id) {
            if constexpr (std::is_same_v<HANDLE, T>)
                nt = id;
            else
                nt = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(id));
        }

        operator HANDLE() const { return nt; }    // NOLINT
        operator DWORD()  const { return win32; } // NOLINT

        operator HANDLE*() { return &nt; }    // NOLINT
        operator DWORD*()  { return &win32; } // NOLINT
    };
}

namespace hy::shim {
    class proc {
        err claim();
        
    public:
        pid_t pid;
        nt::hnd hnd;

        proc() = default;

        err open_pid(pid_t pid);
        err open_hnd(HANDLE handle);

        [[nodiscard]] const nt::hnd& handle() const { return hnd; }

        std::generator<mod&> mod_enum(hy::proc& owner);

        std::size_t mm_read(ptr local_dst, ptr remote_src, std::size_t size);
        std::size_t mm_write(ptr remote_dst, ptr local_src, std::size_t size);
        mem_mode mm_protect(ptr remote_base, std::size_t size, mem_mode mode);
        blk mm_alloc(ptr remote_base, std::size_t size, mem_mode mode);
        bool mm_free(ptr remote_base);
    };
}
