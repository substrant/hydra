#include <hydra/ost.hpp>

#ifdef HY_OS_NT

#include <hydra/img.hpp>

#include <array>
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

        const auto read_many = [&]<typename T>(
            const std::size_t offset,
            T* values,
            const std::size_t count
        ) {
            const auto size = count * sizeof(T);
            owner.m_stream->seek(stm_origin::begin, offset);
            return owner.m_stream->read(reinterpret_cast<std::int8_t*>(values), size) == size;
        };

        const auto descriptor_count = directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
        const auto descriptors_size = descriptor_count * sizeof(IMAGE_IMPORT_DESCRIPTOR);
        if (*directory_offset > owner.size || descriptors_size > owner.size - *directory_offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        std::vector<IMAGE_IMPORT_DESCRIPTOR> descriptors(descriptor_count);
        if (descriptor_count && !read_many(*directory_offset, descriptors.data(), descriptor_count)) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        for (const auto& descriptor : descriptors) {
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

            const auto lookup_count =
                (owner.size - std::min(owner.size, *lookup_offset)) / sizeof(IMAGE_THUNK_DATA);
            const auto thunk_count =
                (owner.size - std::min(owner.size, *thunk_offset)) / sizeof(IMAGE_THUNK_DATA);
            const auto count = std::min(lookup_count, thunk_count);

            constexpr auto chunk_size = 0x1000 / sizeof(IMAGE_THUNK_DATA);
            std::array<IMAGE_THUNK_DATA, chunk_size> thunks{};
            bool terminated = false;

            for (std::size_t thunk_index = 0; thunk_index < count && !terminated;) {
                const auto lookup_address = owner.base + *lookup_offset + thunk_index * sizeof(IMAGE_THUNK_DATA);
                const auto page_remaining = 0x1000 - (lookup_address.i & 0xFFF);
                const auto page_count = std::max<std::size_t>(1, page_remaining / sizeof(IMAGE_THUNK_DATA));
                const auto read_count = std::min({ count - thunk_index, thunks.size(), page_count });

                if (!read_many(
                    *lookup_offset + thunk_index * sizeof(IMAGE_THUNK_DATA),
                    thunks.data(),
                    read_count
                )) {
                    if (error) *error = STA_PARTIAL_READ;
                    co_return;
                }

                for (std::size_t chunk_index = 0; chunk_index < read_count; ++chunk_index) {
                    const auto& thunk = thunks[chunk_index];
                    if (!thunk.u1.AddressOfData) {
                        terminated = true;
                        break;
                    }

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

                    const auto index = thunk_index + chunk_index;
                    co_yield imp(
                        owner.base + *thunk_offset + index * sizeof(thunk),
                        sizeof(thunk),
                        *module,
                        std::move(name),
                        ordinal
                    );
                }

                thunk_index += read_count;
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

        const auto read_many = [&]<typename T>(
            const std::size_t offset,
            T* values,
            const std::size_t count
        ) {
            const auto size = count * sizeof(T);
            owner.m_stream->seek(stm_origin::begin, offset);
            return owner.m_stream->read(reinterpret_cast<std::int8_t*>(values), size) == size;
        };

        const auto descriptor_count = directory.Size / sizeof(IMAGE_DELAYLOAD_DESCRIPTOR);
        const auto descriptors_size = descriptor_count * sizeof(IMAGE_DELAYLOAD_DESCRIPTOR);
        if (*directory_offset > owner.size || descriptors_size > owner.size - *directory_offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        std::vector<IMAGE_DELAYLOAD_DESCRIPTOR> descriptors(descriptor_count);
        if (descriptor_count && !read_many(*directory_offset, descriptors.data(), descriptor_count)) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        for (const auto& descriptor : descriptors) {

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
            const auto count = std::min(lookup_count, thunk_count);

            constexpr auto chunk_size = 0x1000 / sizeof(IMAGE_THUNK_DATA);
            std::array<IMAGE_THUNK_DATA, chunk_size> thunks{};
            bool terminated = false;

            for (std::size_t thunk_index = 0; thunk_index < count && !terminated;) {
                const auto lookup_address = owner.base + *lookup_offset + thunk_index * sizeof(IMAGE_THUNK_DATA);
                const auto page_remaining = 0x1000 - (lookup_address.i & 0xFFF);
                const auto page_count = std::max<std::size_t>(1, page_remaining / sizeof(IMAGE_THUNK_DATA));
                const auto read_count = std::min({ count - thunk_index, thunks.size(), page_count });

                if (!read_many(
                    *lookup_offset + thunk_index * sizeof(IMAGE_THUNK_DATA),
                    thunks.data(),
                    read_count
                )) {
                    if (error) *error = STA_PARTIAL_READ;
                    co_return;
                }

                for (std::size_t chunk_index = 0; chunk_index < read_count; ++chunk_index) {
                    const auto& thunk = thunks[chunk_index];
                    if (!thunk.u1.AddressOfData) {
                        terminated = true;
                        break;
                    }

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

                    const auto index = thunk_index + chunk_index;
                    co_yield imp(
                        owner.base + *thunk_offset + index * sizeof(thunk),
                        sizeof(thunk),
                        *module,
                        std::move(name),
                        ordinal
                    );
                }

                thunk_index += read_count;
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

        const auto read_many = [&]<typename T>(
            const std::size_t offset,
            T* values,
            const std::size_t count
        ) {
            const auto size = count * sizeof(T);
            owner.m_stream->seek(stm_origin::begin, offset);
            return owner.m_stream->read(reinterpret_cast<std::int8_t*>(values), size) == size;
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

        const auto functions_size = static_cast<std::size_t>(exports.NumberOfFunctions) * sizeof(DWORD);
        const auto names_size = static_cast<std::size_t>(exports.NumberOfNames) * sizeof(DWORD);
        const auto ordinals_size = static_cast<std::size_t>(exports.NumberOfNames) * sizeof(WORD);
        if (*functions_offset > owner.size || functions_size > owner.size - *functions_offset ||
            (exports.NumberOfNames && (
                *names_offset > owner.size || names_size > owner.size - *names_offset ||
                *ordinals_offset > owner.size || ordinals_size > owner.size - *ordinals_offset
            ))) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        std::vector<DWORD> function_rvas(exports.NumberOfFunctions);
        std::vector<DWORD> name_rvas(exports.NumberOfNames);
        std::vector<WORD> ordinal_indices(exports.NumberOfNames);
        if ((exports.NumberOfFunctions &&
            !read_many(*functions_offset, function_rvas.data(), function_rvas.size())) ||
            (exports.NumberOfNames && (
                !read_many(*names_offset, name_rvas.data(), name_rvas.size()) ||
                !read_many(*ordinals_offset, ordinal_indices.data(), ordinal_indices.size())
            ))) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        std::vector<std::optional<std::string>> names(exports.NumberOfFunctions);
        for (DWORD name_index = 0; name_index < exports.NumberOfNames; ++name_index) {
            const auto name_rva = name_rvas[name_index];
            const auto ordinal_index = ordinal_indices[name_index];
            if (ordinal_index >= names.size()) {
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
            const auto function_rva = function_rvas[function_index];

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

        const auto read = [&](const std::size_t offset, void* data, const std::size_t size) {
            stream.seek(stm_origin::begin, static_cast<std::ptrdiff_t>(offset));

            return stream.read(
                reinterpret_cast<std::int8_t*>(data), size
            ) == size;
        };

        const auto write = [&](const std::size_t offset, const void* data, const std::size_t size) {
            if (writer)
                return writer(owner.base + offset, data, size);

            stream.seek(stm_origin::begin, static_cast<std::ptrdiff_t>(offset));

            return stream.write(
                reinterpret_cast<const std::int8_t*>(data), size
            ) == size;
        };

        const auto valid = [&](std::size_t offset, std::size_t size) {
            return offset <= opt.SizeOfImage &&
                size <= opt.SizeOfImage - offset;
            };

        if (!valid(dir.VirtualAddress, dir.Size))
            return failure;

        std::vector<std::uint8_t> relocations(dir.Size);
        if (!read(dir.VirtualAddress, relocations.data(), relocations.size()))
            return failure;

        std::size_t cursor = 0;
        const auto end = relocations.size();

        while (cursor < end) {
            IMAGE_BASE_RELOCATION block{};

            if (end - cursor < sizeof(block))
                return failure;

            std::memcpy(&block, relocations.data() + cursor, sizeof(block));

            if (block.SizeOfBlock < sizeof(block) ||
                block.SizeOfBlock > end - cursor)
                return failure;

            const auto entries_size = block.SizeOfBlock - sizeof(block);

            if (entries_size % sizeof(WORD))
                return failure;

            const auto count = entries_size / sizeof(WORD);
            const auto page_rva = static_cast<std::size_t>(block.VirtualAddress);
            if (page_rva >= opt.SizeOfImage)
                return failure;

            const auto page_size = std::min<std::size_t>(0x1000, opt.SizeOfImage - page_rva);
            std::array<std::uint8_t, 0x1000> page{};
            std::array<bool, 0x1000> touched{};
            bool page_loaded = false;

            for (std::size_t i = 0; i < count; ++i) {
                WORD entry{};
                std::memcpy(
                    &entry,
                    relocations.data() + cursor + sizeof(block) + i * sizeof(entry),
                    sizeof(entry)
                );

                const auto type = entry >> 12;
                const auto offset = entry & 0xFFF;

                switch (type) {
                case IMAGE_REL_BASED_ABSOLUTE:
                    break;

                case IMAGE_REL_BASED_DIR64: {
                    std::uint64_t value{};

                    if (offset > page_size || sizeof(value) > page_size - offset)
                        return failure;

                    if (!page_loaded) {
                        if (!read(page_rva, page.data(), page_size))
                            return failure;

                        page_loaded = true;
                    }

                    std::memcpy(&value, page.data() + offset, sizeof(value));

                    value += delta;

                    std::memcpy(page.data() + offset, &value, sizeof(value));
                    std::fill_n(touched.begin() + offset, sizeof(value), true);

                    break;
                }

                case IMAGE_REL_BASED_HIGHLOW: {
                    std::uint32_t value{};

                    if (offset > page_size || sizeof(value) > page_size - offset)
                        return failure;

                    if (!page_loaded) {
                        if (!read(page_rva, page.data(), page_size))
                            return failure;

                        page_loaded = true;
                    }

                    std::memcpy(&value, page.data() + offset, sizeof(value));

                    value += static_cast<std::uint32_t>(delta);

                    std::memcpy(page.data() + offset, &value, sizeof(value));
                    std::fill_n(touched.begin() + offset, sizeof(value), true);

                    break;
                }

                default:
                    return failure;
                }
            }

            for (std::size_t begin = 0; begin < page_size;) {
                while (begin < page_size && !touched[begin])
                    ++begin;

                auto end_ = begin;
                while (end_ < page_size && touched[end_])
                    ++end_;

                if (begin < end_ && !write(page_rva + begin, page.data() + begin, end_ - begin))
                    return failure;

                begin = end_;
            }

            cursor += block.SizeOfBlock;
        }

        return STA_SUCCESS;
    }
}

#endif
