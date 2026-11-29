#pragma once

#include <hydra/impl/img.hpp>

#include <hydra/blk.hpp>
#include <hydra/mem.hpp>
#include <hydra/ptr.hpp>
#include <hydra/ost.hpp>
#include <hydra/err.hpp>

#include <cstring>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hy {
    struct seg : blk {
        std::optional<std::string> name;
        mem_mode mode;

    protected:
        ptr img_base;

        std::size_t physical_offset;
        std::size_t virtual_offset;

        std::size_t physical_size;
        std::size_t virtual_size;

    public:
        inline ptr calc_base(const img_state state, ptr base = -1) const {
            if (base == -1) base = img_base;
            return base + (state == img_state::flat ? physical_offset : virtual_offset);
        }
        
        inline std::size_t calc_size(const img_state state) const {
            return state == img_state::flat ? physical_size : virtual_size;
        }

        explicit seg(const img_state state, const ptr image_base, const IMAGE_SECTION_HEADER& header) : img_base(image_base) {
            mode = mem_mode::none;

            physical_offset = header.PointerToRawData;
            virtual_offset = header.VirtualAddress;

            physical_size = header.SizeOfRawData;
            virtual_size = header.Misc.VirtualSize;

            if (header.Characteristics & IMAGE_SCN_MEM_READ)
                mode |= mem_mode::read;

            if (header.Characteristics & IMAGE_SCN_MEM_WRITE)
                mode |= mem_mode::write;

            if (header.Characteristics & IMAGE_SCN_MEM_EXECUTE)
                mode |= mem_mode::exec;

            this->base = calc_base(state);
            this->size = calc_size(state);

            const auto segment_name = reinterpret_cast<const char*>(header.Name);
            name = std::string(segment_name, strnlen(segment_name, sizeof(segment_name)));
        }
    };

    struct imp : blk {
        const std::uint32_t rva;
        const std::string module;
        const std::optional<std::string> name;
        const std::optional<std::uint16_t> ordinal;

        explicit imp(
            const ptr base,
            const std::size_t size,
            const std::uint32_t rva,
            std::string module,
            std::optional<std::string> name,
            const std::optional<std::uint16_t> ordinal
        ) :
            blk(base, size),
            rva(rva),
            module(std::move(module)),
            name(std::move(name)),
            ordinal(ordinal) { }
    };

    struct exp : blk {
        const std::optional<std::string> name;
        const std::uint32_t ordinal;
        const std::optional<std::string> forwarder;

        explicit exp(
            const ptr base,
            std::optional<std::string> name,
            const std::uint32_t ordinal,
            std::optional<std::string> forwarder
        ) :
            blk(base),
            name(std::move(name)),
            ordinal(ordinal),
            forwarder(std::move(forwarder)) { }
    };
}

namespace hy::shim {
    class img {
        std::optional<std::size_t> resolve_rva(hy::img& owner, DWORD rva, const std::vector<seg>& segments);

        std::optional<std::string> read_string(hy::img& owner, std::size_t offset);

        std::optional<std::uint32_t> va_to_rva(hy::img& owner, ULONGLONG address);

        std::optional<IMAGE_TLS_DIRECTORY64> read_tls_directory(
            hy::img& owner,
            const std::vector<seg>& segments,
            err* error
        );

    public:
        err parse(hy::img& owner, img_state state);

        err set_entry_point(hy::img& owner, std::uint32_t rva);

        err commit(hy::img& owner);

        err clear_tls_callbacks(hy::img& owner);

        std::generator<std::uint32_t> tls_callbacks(hy::img& owner, err* error);

        std::optional<std::uint32_t> tls_index_rva(hy::img& owner, err* error);

        std::size_t calc_size(hy::img& owner, img_state state);

        std::generator<seg> segments(hy::img& owner, err* error);

        std::generator<imp> imports(hy::img& owner, err* error);

        std::generator<imp_desc> import_descriptors(hy::img& owner, err* error);

        std::generator<exp> exports(hy::img& owner, err* error);

        err reloc(hy::img& owner, ptr new_base, const reloc_writer& writer);
    };
}
