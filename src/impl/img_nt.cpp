#include <hydra/ost.hpp>

#ifdef HY_OS_NT

#include <hydra/img.hpp>

#include <limits>

namespace hy::shim {
    err img::parse(hy::img& owner, img_state state) {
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

    std::size_t img::calc_size(hy::img& owner, img_state state) {
        if (state == img_state::inherit)
            state = owner.m_state;

        err error = STA_SUCCESS; // todo

        if (state == img_state::header) {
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

    std::generator<seg> img::segments(hy::img& owner, err* error) {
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

    std::optional<std::size_t> img::resolve_rva(
        hy::img& owner, const DWORD rva,
        const std::vector<seg>& segments
    ) {
        if (owner.m_state != img_state::flat)
            return rva;

        if (rva < m_nt.OptionalHeader.SizeOfHeaders)
            return rva;

        for (const auto& segment : segments) {
            const auto virtual_base = segment.calc_base(img_state::mapped, owner.base) - owner.base;
            const auto virtual_size = segment.calc_size(img_state::mapped);

            if (rva < virtual_base || rva >= virtual_base + virtual_size)
                continue;

            const auto physical_base = segment.calc_base(img_state::flat, owner.base) - owner.base;
            return physical_base + (rva - virtual_base);
        }

        return std::nullopt;
    }

    std::optional<std::string> img::read_string(hy::img& owner, const std::size_t offset) {
        if (offset >= owner.size)
            return std::nullopt;

        std::string result;
        char buffer[256];

        owner.m_stream->seek(stm_origin::begin, offset);

        for (auto remaining = owner.size - offset; remaining;) {
            const auto count = std::min(remaining, sizeof(buffer));
            const auto bytes = owner.m_stream->read(reinterpret_cast<int8_t*>(buffer), count);

            if (!bytes)
                return std::nullopt;

            const auto end = std::find(buffer, buffer + bytes, '\0');
            result.append(buffer, end);

            if (end != buffer + bytes)
                return result;

            remaining -= bytes;
        }

        return std::nullopt;
    }

    std::generator<imp> img::imports(hy::img& owner, err* error) {
        if (m_nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT)
            co_return;

        const auto& directory = m_nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!directory.VirtualAddress || !directory.Size)
            co_return;

        std::vector<seg> segments_;
        for (const auto& segment : segments(owner, error))
            segments_.push_back(segment);

        const auto directory_offset = resolve_rva(owner, directory.VirtualAddress, segments_);
        if (!directory_offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        const auto read = [&]<typename T>(const std::size_t offset, T& value) {
            owner.m_stream->seek(stm_origin::begin, offset);
            return owner.m_stream->read(&value) == sizeof(value);
        };

        const auto descriptor_count = directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
        for (std::size_t descriptor_index = 0; descriptor_index < descriptor_count; ++descriptor_index) {
            IMAGE_IMPORT_DESCRIPTOR descriptor{};
            if (!read(*directory_offset + descriptor_index * sizeof(descriptor), descriptor)) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            if (!descriptor.Name && !descriptor.FirstThunk && !descriptor.OriginalFirstThunk)
                co_return;

            const auto module_offset = resolve_rva(owner, descriptor.Name, segments_);
            const auto module = module_offset ? read_string(owner, *module_offset) : std::nullopt;
            if (!module) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            const auto lookup_rva = descriptor.OriginalFirstThunk
                ? descriptor.OriginalFirstThunk
                : descriptor.FirstThunk;
            const auto lookup_offset = resolve_rva(owner, lookup_rva, segments_);
            const auto thunk_offset = resolve_rva(owner, descriptor.FirstThunk, segments_);
            if (!lookup_offset || !thunk_offset) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            const auto thunk_count = (owner.size - std::min(owner.size, *lookup_offset)) / sizeof(IMAGE_THUNK_DATA);
            for (std::size_t thunk_index = 0; thunk_index < thunk_count; ++thunk_index) {
                IMAGE_THUNK_DATA thunk{};
                if (!read(*lookup_offset + thunk_index * sizeof(thunk), thunk)) {
                    if (error) *error = STA_PARTIAL_READ;
                    co_return;
                }

                if (!thunk.u1.AddressOfData)
                    break;

                std::optional<std::string> name;
                std::optional<std::uint16_t> ordinal;

                if (IMAGE_SNAP_BY_ORDINAL(thunk.u1.Ordinal)) {
                    ordinal = static_cast<std::uint16_t>(IMAGE_ORDINAL(thunk.u1.Ordinal));
                }
                else {
                    const auto name_offset = resolve_rva(
                        owner,
                        static_cast<DWORD>(thunk.u1.AddressOfData),
                        segments_
                    );

                    if (name_offset)
                        name = read_string(owner, *name_offset + FIELD_OFFSET(IMAGE_IMPORT_BY_NAME, Name));

                    if (!name) {
                        if (error) *error = STA_PARTIAL_READ;
                        co_return;
                    }
                }

                co_yield imp(
                    owner.base + *thunk_offset + thunk_index * sizeof(thunk),
                    sizeof(thunk),
                    *module,
                    std::move(name),
                    ordinal
                );
            }
        }
    }

    std::generator<imp> img::delay_imports(hy::img& owner, err* error) {
        if (m_nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT)
            co_return;

        const auto& directory = m_nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
        if (!directory.VirtualAddress || !directory.Size)
            co_return;

        std::vector<seg> segments_;
        for (const auto& segment : segments(owner, error))
            segments_.push_back(segment);

        const auto directory_offset = resolve_rva(owner, directory.VirtualAddress, segments_);
        if (!directory_offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        const auto read = [&]<typename T>(const std::size_t offset, T& value) {
            owner.m_stream->seek(stm_origin::begin, offset);
            return owner.m_stream->read(&value) == sizeof(value);
        };

        const auto descriptor_count = directory.Size / sizeof(IMAGE_DELAYLOAD_DESCRIPTOR);
        for (std::size_t descriptor_index = 0; descriptor_index < descriptor_count; ++descriptor_index) {
            IMAGE_DELAYLOAD_DESCRIPTOR descriptor{};
            if (!read(*directory_offset + descriptor_index * sizeof(descriptor), descriptor)) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            if (!descriptor.Attributes.AllAttributes &&
                !descriptor.DllNameRVA &&
                !descriptor.ModuleHandleRVA &&
                !descriptor.ImportAddressTableRVA &&
                !descriptor.ImportNameTableRVA &&
                !descriptor.BoundImportAddressTableRVA &&
                !descriptor.UnloadInformationTableRVA &&
                !descriptor.TimeDateStamp)
                co_return;

            const auto rva_based = (descriptor.Attributes.AllAttributes & 1) != 0;
            const auto to_rva = [&](std::uint64_t value) -> std::optional<DWORD> {
                if (!rva_based) {
                    const auto image_base = static_cast<std::uint64_t>(m_nt.OptionalHeader.ImageBase);
                    if (value < image_base)
                        return std::nullopt;

                    value -= image_base;
                }

                if (value > std::numeric_limits<DWORD>::max())
                    return std::nullopt;

                return static_cast<DWORD>(value);
            };

            const auto module_rva = to_rva(descriptor.DllNameRVA);
            const auto lookup_rva = to_rva(
                descriptor.ImportNameTableRVA
                    ? descriptor.ImportNameTableRVA
                    : descriptor.ImportAddressTableRVA
            );
            const auto thunk_rva = to_rva(descriptor.ImportAddressTableRVA);
            if (!module_rva || !lookup_rva || !thunk_rva) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            const auto module_offset = resolve_rva(owner, *module_rva, segments_);
            const auto module = module_offset ? read_string(owner, *module_offset) : std::nullopt;
            const auto lookup_offset = resolve_rva(owner, *lookup_rva, segments_);
            const auto thunk_offset = resolve_rva(owner, *thunk_rva, segments_);
            if (!module || !lookup_offset || !thunk_offset) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            const auto lookup_count =
                (owner.size - std::min(owner.size, *lookup_offset)) / sizeof(IMAGE_THUNK_DATA);
            const auto thunk_count =
                (owner.size - std::min(owner.size, *thunk_offset)) / sizeof(IMAGE_THUNK_DATA);

            for (std::size_t thunk_index = 0;
                thunk_index < std::min(lookup_count, thunk_count);
                ++thunk_index) {
                IMAGE_THUNK_DATA thunk{};
                if (!read(*lookup_offset + thunk_index * sizeof(thunk), thunk)) {
                    if (error) *error = STA_PARTIAL_READ;
                    co_return;
                }

                if (!thunk.u1.AddressOfData)
                    break;

                std::optional<std::string> name;
                std::optional<std::uint16_t> ordinal;

                if (IMAGE_SNAP_BY_ORDINAL(thunk.u1.Ordinal)) {
                    ordinal = static_cast<std::uint16_t>(IMAGE_ORDINAL(thunk.u1.Ordinal));
                }
                else {
                    const auto name_rva = to_rva(thunk.u1.AddressOfData);
                    const auto name_offset = name_rva
                        ? resolve_rva(owner, *name_rva, segments_)
                        : std::nullopt;

                    if (name_offset)
                        name = read_string(owner, *name_offset + FIELD_OFFSET(IMAGE_IMPORT_BY_NAME, Name));

                    if (!name) {
                        if (error) *error = STA_PARTIAL_READ;
                        co_return;
                    }
                }

                co_yield imp(
                    owner.base + *thunk_offset + thunk_index * sizeof(thunk),
                    sizeof(thunk),
                    *module,
                    std::move(name),
                    ordinal
                );
            }
        }
    }

    std::generator<exp> img::exports(hy::img& owner, err* error) {
        if (m_nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
            co_return;

        const auto& directory = m_nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!directory.VirtualAddress || !directory.Size)
            co_return;

        std::vector<seg> segments_;
        for (const auto& segment : segments(owner, error))
            segments_.push_back(segment);

        const auto directory_offset = resolve_rva(owner, directory.VirtualAddress, segments_);
        if (!directory_offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        const auto read = [&]<typename T>(const std::size_t offset, T& value) {
            owner.m_stream->seek(stm_origin::begin, offset);
            return owner.m_stream->read(&value) == sizeof(value);
        };

        IMAGE_EXPORT_DIRECTORY exports{};
        if (!read(*directory_offset, exports)) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        const auto functions_offset = resolve_rva(owner, exports.AddressOfFunctions, segments_);
        const auto names_offset = resolve_rva(owner, exports.AddressOfNames, segments_);
        const auto ordinals_offset = resolve_rva(owner, exports.AddressOfNameOrdinals, segments_);
        if (!functions_offset || (exports.NumberOfNames && (!names_offset || !ordinals_offset))) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        std::vector<std::optional<std::string>> names(exports.NumberOfFunctions);
        for (DWORD name_index = 0; name_index < exports.NumberOfNames; ++name_index) {
            DWORD name_rva;
            WORD ordinal_index;
            if (!read(*names_offset + name_index * sizeof(name_rva), name_rva) ||
                !read(*ordinals_offset + name_index * sizeof(ordinal_index), ordinal_index) ||
                ordinal_index >= names.size()) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            const auto name_offset = resolve_rva(owner, name_rva, segments_);
            if (!name_offset || !(names[ordinal_index] = read_string(owner, *name_offset))) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }
        }

        for (DWORD function_index = 0; function_index < exports.NumberOfFunctions; ++function_index) {
            DWORD function_rva;
            if (!read(*functions_offset + function_index * sizeof(function_rva), function_rva)) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            if (!function_rva)
                continue;

            const auto function_offset = resolve_rva(owner, function_rva, segments_);
            if (!function_offset) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            std::optional<std::string> forwarder;
            if (function_rva >= directory.VirtualAddress &&
                function_rva < directory.VirtualAddress + directory.Size) {
                forwarder = read_string(owner, *function_offset);
                if (!forwarder) {
                    if (error) *error = STA_PARTIAL_READ;
                    co_return;
                }
            }

            co_yield exp(
                owner.base + *function_offset,
                std::move(names[function_index]),
                exports.Base + function_index,
                std::move(forwarder)
            );
        }
    }

    err img::reloc(hy::img& owner, ptr new_base, const reloc_writer& writer) {
        ptr old_base = m_nt.OptionalHeader.ImageBase;

        if (old_base == new_base)
            return STA_SUCCESS;

        auto& stream = *owner.m_stream;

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

        constexpr auto failure = static_cast<err>(-1);

        if (owner.m_state != img_state::mapped)
            return failure;

        const auto& opt = m_nt.OptionalHeader;

        if (opt.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_BASERELOC)
            return failure;

        const auto& dir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

        if (!dir.VirtualAddress || !dir.Size)
            return failure;

        const auto delta =
            static_cast<std::uint64_t>(new_base) -
            static_cast<std::uint64_t>(old_base);

        const auto read = [&]<typename T>(std::size_t offset, T & value) {
            stream.seek(stm_origin::begin, static_cast<std::ptrdiff_t>(offset));

            return stream.read(
                reinterpret_cast<std::int8_t*>(&value), sizeof(T)
            ) == sizeof(T);
        };

        const auto write = [&]<typename T>(std::size_t offset, const T & value) {
            if (writer)
                return writer(owner.base + offset, &value, sizeof(T));

            stream.seek(stm_origin::begin, static_cast<std::ptrdiff_t>(offset));

            return stream.write(
                reinterpret_cast<const std::int8_t*>(&value), sizeof(T)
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
                const auto rva = static_cast<std::size_t>(block.VirtualAddress) + offset;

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
