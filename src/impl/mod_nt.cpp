#include <hydra/ost.hpp>

#ifdef HY_OS_NT

#include <hydra/mod.hpp>

namespace hy::shim {
    err mod::parse(hy::mod& owner, mod_state state) {
        owner.base = owner.m_stream->seek(stm_origin::begin);

        if (owner.m_stream->read(&m_dos) != sizeof(m_dos))
            return STA_PARTIAL_READ;

        if (m_dos.e_magic != IMAGE_DOS_SIGNATURE)
            return (err)-100;

        if (!m_dos.e_lfanew)
            return (err)-101;

        owner.m_stream->seek(stm_origin::begin, m_dos.e_lfanew);

        if (owner.m_stream->read(&m_nt) != sizeof(m_nt))
            return STA_PARTIAL_READ;

        if (m_nt.Signature != IMAGE_NT_SIGNATURE)
            return (err)-200;

        owner.size = calc_size(owner, state);
        return STA_SUCCESS;
    }

    std::size_t mod::calc_size(hy::mod& owner, mod_state state) {
        if (state == mod_state::inherit)
            state = owner.m_state;

        err error = STA_SUCCESS; // todo

        if (state == mod_state::header) {
            auto generator = segments(owner, &error);
            const auto first_it = generator.begin();
            if (error != STA_SUCCESS) return sizeof(m_dos) + sizeof(m_nt);

            return (*first_it).base - owner.base;
        }
        else {
            std::size_t max_end = 0;

            for (const auto& segment : segments(owner, &error)) {
                const auto end = segment.calc_base(state) + segment.calc_size(state);
                max_end = std::max<size_t>(end, max_end);
            }

            return max_end - owner.base;
        }
    }

    std::generator<seg> mod::segments(hy::mod& owner, err* error) {
        const auto count = m_nt.FileHeader.NumberOfSections;
        if (count == 0) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        const auto offset = FIELD_OFFSET(IMAGE_NT_HEADERS, OptionalHeader) + m_nt.FileHeader.SizeOfOptionalHeader;
        if (!offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        IMAGE_SECTION_HEADER header;
        owner.m_stream->seek(stm_origin::begin, m_dos.e_lfanew + offset);

        for (WORD i = 0; i < count; i++) {
            if (!owner.m_stream->read(&header)) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            co_yield seg(owner.m_state, owner.base, header);
        }
    }

    err mod::reloc(hy::mod& owner, ptr new_base) {
        ptr old_base = m_nt.OptionalHeader.ImageBase;

        if (old_base == new_base)
            return STA_SUCCESS;

        auto& stream = *owner.m_stream;

        // Preserve stream state.
        struct guard {
            stm& stream;
            std::size_t position;
            stm_mode mode;

            ~guard() {
                stream.position = position;
                stream.mode = mode;
            }
        } restore{ stream, stream.position, stream.mode };

        stream.mode = stm_mode::absolute;

        // Replace with the appropriate Hydra error constant.
        constexpr auto failure = static_cast<err>(-1);

        if (owner.m_state != mod_state::mapped)
            return failure;

        const auto& opt = m_nt.OptionalHeader;

        if (opt.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_BASERELOC)
            return failure;

        const auto& dir =
            opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

        if (!dir.VirtualAddress || !dir.Size)
            return failure;

        const auto delta =
            static_cast<std::uint64_t>(new_base) -
            static_cast<std::uint64_t>(old_base);

        const auto read = [&]<typename T>(std::size_t offset, T & value) {
            stream.position = offset;

            return stream.read(
                reinterpret_cast<std::int8_t*>(&value),
                sizeof(T)
            ) == sizeof(T);
        };

        const auto write = [&]<typename T>(std::size_t offset, const T & value) {
            stream.position = offset;

            return stream.write(
                reinterpret_cast<const std::int8_t*>(&value),
                sizeof(T)
            ) == sizeof(T);
        };

        const auto valid = [&](std::size_t offset, std::size_t size) {
            return offset <= opt.SizeOfImage &&
                size <= opt.SizeOfImage - offset;
            };

        if (!valid(dir.VirtualAddress, dir.Size))
            return failure;

        std::size_t cursor = dir.VirtualAddress;
        const std::size_t end = cursor + dir.Size;

        while (cursor < end) {
            IMAGE_BASE_RELOCATION block{};

            if (end - cursor < sizeof(block))
                return failure;

            if (!read(cursor, block))
                return failure;

            if (block.SizeOfBlock < sizeof(block) ||
                block.SizeOfBlock > end - cursor)
                return failure;

            const auto entries_size = block.SizeOfBlock - sizeof(block);

            if (entries_size % sizeof(WORD))
                return failure;

            const auto count = entries_size / sizeof(WORD);

            for (std::size_t i = 0; i < count; ++i) {
                WORD entry{};

                if (!read(cursor + sizeof(block) + i * sizeof(entry), entry))
                    return failure;

                const auto type = entry >> 12;
                const auto offset = entry & 0xFFF;

                const auto rva =
                    static_cast<std::size_t>(block.VirtualAddress) + offset;

                switch (type) {
                case IMAGE_REL_BASED_ABSOLUTE:
                    break;

                case IMAGE_REL_BASED_DIR64: {
                    std::uint64_t value{};

                    if (!valid(rva, sizeof(value)) || !read(rva, value))
                        return failure;

                    value += delta;

                    if (!write(rva, value))
                        return failure;

                    break;
                }

                case IMAGE_REL_BASED_HIGHLOW: {
                    std::uint32_t value{};

                    if (!valid(rva, sizeof(value)) || !read(rva, value))
                        return failure;

                    value += static_cast<std::uint32_t>(delta);

                    if (!write(rva, value))
                        return failure;

                    break;
                }

                default:
                    return failure;
                }
            }

            cursor += block.SizeOfBlock;
        }

        return STA_SUCCESS;
    }
}

#endif
