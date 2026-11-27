#pragma once

#include <hydra/ost.hpp>

#ifndef HYDRA_NO_EXCEPT
#   include <stdexcept>
#   include <format>
#endif

namespace hy::nt {
    extern thread_local NTSTATUS last_status;

#ifndef HYDRA_NO_EXCEPT
    struct win32_error : std::runtime_error {
        win32_error(const std::string_view message = {}) // NOLINT
            : win32_error(GetLastError(), message) {
        }

        win32_error(const DWORD status, const std::string_view message = {}) // NOLINT
            : std::runtime_error(std::format("{}: 0x{:08X}", message, status)) {}

        static void assert(const std::string_view message = {}) {
            const auto status = GetLastError();
            if (status != ERROR_SUCCESS) throw win32_error(status, message);
        }
    };

    struct error : std::runtime_error {
        error(const NTSTATUS status, const std::string_view message = {}) // NOLINT
            : std::runtime_error(std::format("{}: 0x{:08X}", message, static_cast<ULONG>(status))) {}

        static void assert(const NTSTATUS status, const std::string_view message = {}) {
            if (!NT_SUCCESS(status)) throw error(status, message);
        }
    };
#endif
}
