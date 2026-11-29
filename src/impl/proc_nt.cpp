#include <hydra/ost.hpp>

#ifdef HY_OS_NT

#include <hydra/impl/proc_nt.hpp>
#include <hydra/nt/err.hpp>

#include "hydra/procstm.hpp"
#include "hydra/nt/str.hpp"

namespace {
    constexpr DWORD protection_map[] = {
        PAGE_NOACCESS,             // ---
        PAGE_READONLY,             // r--
        PAGE_READWRITE,            // -w-
        PAGE_READWRITE,            // rw-
        PAGE_EXECUTE,              // --x
        PAGE_EXECUTE_READ,         // r-x
        PAGE_EXECUTE_READWRITE,    // -wx
        PAGE_EXECUTE_READWRITE     // rwx
    };

    constexpr ULONG get_protection(const hy::mem_mode mode) {
        const auto rwx = mode & (hy::mem_mode::read | hy::mem_mode::write | hy::mem_mode::exec);
        ULONG protection = protection_map[static_cast<std::uint8_t>(rwx)];

        if ((mode & hy::mem_mode::guard) != hy::mem_mode::none)
            protection |= PAGE_GUARD;

        return protection;
    }

    constexpr hy::mem_mode get_mem_mode(const ULONG protection) {
        constexpr hy::mem_mode modes[] = {
            hy::mem_mode::none,
            hy::mem_mode::read,
            hy::mem_mode::read | hy::mem_mode::write,
            hy::mem_mode::read | hy::mem_mode::write,
            hy::mem_mode::exec,
            hy::mem_mode::read | hy::mem_mode::exec,
            hy::mem_mode::read | hy::mem_mode::write | hy::mem_mode::exec,
            hy::mem_mode::read | hy::mem_mode::write | hy::mem_mode::exec
        };

        auto mode = modes[std::countr_zero(protection & 0xFF)];

        if (protection & PAGE_GUARD)
            mode |= hy::mem_mode::guard;

        return mode;
    }
}

namespace hy::shim {
    err proc::claim() {
        // Missing process ID
        if (hnd && !pid.nt) {
            PROCESS_BASIC_INFORMATION pbi;
            ULONG ret_len;

            if (!NT_SUCCESS(nt::last_status = NtQueryInformationProcess(
                hnd,
                ProcessBasicInformation,
                &pbi,
                sizeof(pbi),
                &ret_len
            ))) return ERR_NATIVE_ERROR;

            pid.nt = pbi.UniqueProcessId;
        }

        // Missing process handle
        else if (pid.nt && !hnd) {
            CLIENT_ID cid;
            cid.UniqueProcess = pid.nt;
            cid.UniqueThread = nullptr;

            OBJECT_ATTRIBUTES attr;
            InitializeObjectAttributes(&attr, nullptr, 0, nullptr, nullptr);

            if (!NT_SUCCESS(nt::last_status = NtOpenProcess(
                &hnd.value,
                PROCESS_ALL_ACCESS,
                &attr,
                &cid
            ))) return ERR_NATIVE_ERROR;
        }

        else {
            return (err)-111;
        }

        return STA_SUCCESS;
    }

    err proc::open_pid(const pid_t pid) {
        this->pid = pid;
        return claim();
    }

    err proc::open_hnd(const HANDLE handle) {
        hnd.reset(handle, true);
        return claim();
    }

    std::generator<mod&> proc::mod_enum(hy::proc& owner) {
        PROCESS_BASIC_INFORMATION info;
        ptr ldr_addr;

        union {
            LIST_ENTRY l;
            LDR_DATA_TABLE_ENTRY t;
        } ldr_entry;
        
        if (!NT_SUCCESS(nt::last_status = NtQueryInformationProcess(
            hnd,
            ProcessBasicInformation,
            &info,
            sizeof(info),
            nullptr
        ))) co_return;

        if (mm_read(
            ptr(&ldr_addr),
            static_cast<ptr>(info.PebBaseAddress) + offsetof(PEB, Ldr),
            sizeof(ldr_addr)
        ) != sizeof(ldr_addr)) {
            nt::last_status = STA_PARTIAL_READ;
            co_return;
        }

        if (mm_read(
            ptr(&ldr_addr),
            ldr_addr + offsetof(PEB_LDR_DATA, InLoadOrderModuleList),
            sizeof(ldr_addr)
        ) != sizeof(ldr_addr)) {
            nt::last_status = STA_PARTIAL_READ;
            co_return;
        }

        ptr head = ldr_addr;
        for (;;) {
            if (mm_read(ptr(&ldr_entry), ldr_addr, sizeof(ldr_entry)) != sizeof(ldr_entry)) {
                nt::last_status = STA_PARTIAL_READ;
                co_return;
            }

            if ((ldr_addr = ldr_entry.l.Flink) == head)
                break;

            std::wstring name_ws(ldr_entry.t.BaseDllName.Length / sizeof(wchar_t), L'0');
            mm_read(name_ws.data(), ldr_entry.t.BaseDllName.Buffer, ldr_entry.t.BaseDllName.Length);

            procstm stm(owner, blk{ ldr_entry.t.DllBase, ldr_entry.t.SizeOfImage });
            mod mod(hy::img(std::move(stm), img_state::mapped), nt::unicode_to_string(name_ws));

            mod.parse();
            co_yield mod;
        }

        co_return;
    }

    std::size_t proc::mm_read(const ptr local_dst, const ptr remote_src, const std::size_t size) {
        SIZE_T bytes_read = 0;
            
        nt::last_status = NtReadVirtualMemory(
            hnd,
            remote_src,
            local_dst,
            size,
            &bytes_read
        );
            
        return bytes_read;
    }

    std::size_t proc::mm_write(const ptr remote_dst, const ptr local_src, const std::size_t size) {
        SIZE_T bytes_read = 0;

        nt::last_status = NtWriteVirtualMemory(
            hnd,
            remote_dst,
            local_src,
            size,
            &bytes_read
        );

        return bytes_read;
    }

    mem_mode proc::mm_protect(const ptr remote_base, std::size_t size, const mem_mode mode) {
        auto base = remote_base.u;
        auto protection = get_protection(mode);

        if (!NT_SUCCESS(nt::last_status = NtProtectVirtualMemory(
            hnd,
            &base,
            &size,
            protection,
            &protection
        ))) return mem_mode::none;

        return get_mem_mode(protection);
    }

    blk proc::mm_alloc(const ptr remote_base, std::size_t size, const mem_mode mode) {
        auto base = remote_base.u;
        const auto protection = get_protection(mode);
        
        if (!NT_SUCCESS(nt::last_status = NtAllocateVirtualMemory(
            hnd,
            &base,
            0,
            &size,
            MEM_COMMIT | MEM_RESERVE,
            protection
        ))) return blk(0);

        return blk(base, size);
    }

    bool proc::mm_free(const ptr remote_base) {
        std::size_t size = 0;
        return NT_SUCCESS(nt::last_status = NtFreeVirtualMemory(
            hnd,
            remote_base,
            &size,
            MEM_RELEASE
        ));
    }
}

#endif
