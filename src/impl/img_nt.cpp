#include <hydra/ost.hpp>

#ifdef HY_OS_NT

#include <hydra/img.hpp>

#include <limits>

namespace hy::shim {
    err img::parse(hy::img& owner, img_state state) {
        owner.base = owner.m_stream->seek(stm_origin::begin);

        if (owner.m_stream->read(&owner.dos_header) != sizeof(owner.dos_header))
            return STA_PARTIAL_READ;

        if (owner.dos_header.e_magic != IMAGE_DOS_SIGNATURE)
            return (err)-100;

        if (!owner.dos_header.e_lfanew)
            return (err)-101;

        owner.m_stream->seek(stm_origin::begin, owner.dos_header.e_lfanew);

        if (owner.m_stream->read(&owner.nt_headers) != sizeof(owner.nt_headers))
            return STA_PARTIAL_READ;

        if (owner.nt_headers.Signature != IMAGE_NT_SIGNATURE)
            return (err)-200;

        owner.size = calc_size(owner, state);
        return STA_SUCCESS;
    }

    err img::commit(hy::img& owner) {
        owner.m_stream->seek(stm_origin::begin);
        if (owner.m_stream->write(owner.dos_header) != sizeof(owner.dos_header))
            return STA_PARTIAL_READ;

        owner.m_stream->seek(stm_origin::begin, owner.dos_header.e_lfanew);
        return owner.m_stream->write(owner.nt_headers) == sizeof(owner.nt_headers)
            ? STA_SUCCESS : STA_PARTIAL_READ;
    }

    err img::set_entry_point(hy::img& owner, const std::uint32_t rva) {
        owner.nt_headers.OptionalHeader.AddressOfEntryPoint = rva;
        return STA_SUCCESS;
    }

    err img::clear_tls_callbacks(hy::img& owner) {
        if (owner.nt_headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_TLS)
            return STA_SUCCESS;

        const auto& directory = owner.nt_headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
        if (!directory.VirtualAddress)
            return STA_SUCCESS;

        err error = STA_SUCCESS;
        std::vector<seg> segments_;
        for (const auto& segment : segments(owner, &error))
            segments_.push_back(segment);
        if (error != STA_SUCCESS)
            return error;

        const auto directory_offset = resolve_rva(owner, directory.VirtualAddress, segments_);
        if (!directory_offset)
            return STA_PARTIAL_READ;

        IMAGE_TLS_DIRECTORY64 tls{};
        owner.m_stream->seek(stm_origin::begin, *directory_offset);
        if (owner.m_stream->read(&tls) != sizeof(tls))
            return STA_PARTIAL_READ;
        if (!tls.AddressOfCallBacks)
            return STA_SUCCESS;

        if (tls.AddressOfCallBacks < owner.nt_headers.OptionalHeader.ImageBase)
            return STA_PARTIAL_READ;
        const auto callbacks_rva = tls.AddressOfCallBacks - owner.nt_headers.OptionalHeader.ImageBase;
        if (callbacks_rva > std::numeric_limits<DWORD>::max())
            return STA_PARTIAL_READ;

        const auto callbacks_offset = resolve_rva(
            owner,
            static_cast<DWORD>(callbacks_rva),
            segments_
        );
        if (!callbacks_offset)
            return STA_PARTIAL_READ;

        constexpr ULONGLONG terminator = 0;
        owner.m_stream->seek(stm_origin::begin, *callbacks_offset);
        return owner.m_stream->write(terminator) == sizeof(terminator)
            ? STA_SUCCESS
            : STA_PARTIAL_READ;
    }

    std::optional<std::uint32_t> img::va_to_rva(hy::img& owner, const ULONGLONG address) {
        const auto image_base = owner.nt_headers.OptionalHeader.ImageBase;
        if (address < image_base || address - image_base > std::numeric_limits<std::uint32_t>::max())
            return std::nullopt;

        return static_cast<std::uint32_t>(address - image_base);
    }

    std::optional<IMAGE_TLS_DIRECTORY64> img::read_tls_directory(
        hy::img& owner,
        const std::vector<seg>& segments,
        err* error
    ) {
        if (owner.nt_headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_TLS)
            return std::nullopt;

        const auto& directory = owner.nt_headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
        if (!directory.VirtualAddress)
            return std::nullopt;

        const auto directory_offset = resolve_rva(owner, directory.VirtualAddress, segments);
        if (!directory_offset) {
            if (error) *error = STA_PARTIAL_READ;
            return std::nullopt;
        }

        IMAGE_TLS_DIRECTORY64 tls{};
        owner.m_stream->seek(stm_origin::begin, *directory_offset);
        if (owner.m_stream->read(&tls) != sizeof(tls)) {
            if (error) *error = STA_PARTIAL_READ;
            return std::nullopt;
        }

        return tls;
    }

    std::generator<std::uint32_t> img::tls_callbacks(hy::img& owner, err* error) {
        std::vector<seg> segments_;
        for (const auto& segment : segments(owner, error))
            segments_.push_back(segment);

        const auto tls = read_tls_directory(owner, segments_, error);
        if (!tls || !tls->AddressOfCallBacks)
            co_return;

        const auto callbacks_rva = va_to_rva(owner, tls->AddressOfCallBacks);
        if (!callbacks_rva) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        const auto callbacks_offset = resolve_rva(owner, *callbacks_rva, segments_);
        if (!callbacks_offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        for (std::size_t callback_index = 0;; ++callback_index) {
            ULONGLONG callback = 0;
            owner.m_stream->seek(stm_origin::begin, *callbacks_offset + callback_index * sizeof(callback));
            if (owner.m_stream->read(&callback) != sizeof(callback)) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            if (!callback)
                co_return;

            const auto callback_rva = va_to_rva(owner, callback);
            if (!callback_rva) {
                if (error) *error = STA_PARTIAL_READ;
                co_return;
            }

            co_yield *callback_rva;
        }
    }

    std::optional<std::uint32_t> img::tls_index_rva(hy::img& owner, err* error) {
        std::vector<seg> segments_;
        for (const auto& segment : segments(owner, error))
            segments_.push_back(segment);

        const auto tls = read_tls_directory(owner, segments_, error);
        if (!tls || !tls->AddressOfIndex)
            return std::nullopt;

        const auto index_rva = va_to_rva(owner, tls->AddressOfIndex);
        if (!index_rva && error)
            *error = STA_PARTIAL_READ;

        return index_rva;
    }

    std::size_t img::calc_size(hy::img& owner, img_state state) {
        if (state == img_state::inherit)
            state = owner.m_state;

        err error = STA_SUCCESS; // todo

        if (state == img_state::header) {
            auto generator = segments(owner, &error);
            const auto first_it = generator.begin();
            if (error != STA_SUCCESS)
                return sizeof(owner.dos_header) + sizeof(owner.nt_headers);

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
        const auto count = owner.nt_headers.FileHeader.NumberOfSections;
        if (count == 0) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        const auto offset = FIELD_OFFSET(IMAGE_NT_HEADERS, OptionalHeader) +
            owner.nt_headers.FileHeader.SizeOfOptionalHeader;
        if (!offset) {
            if (error) *error = STA_PARTIAL_READ;
            co_return;
        }

        IMAGE_SECTION_HEADER header;
        owner.m_stream->seek(stm_origin::begin, owner.dos_header.e_lfanew + offset);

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

        if (rva < owner.nt_headers.OptionalHeader.SizeOfHeaders)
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

    std::generator<imp_desc> img::import_descriptors(hy::img& owner, err* error) {
        if (owner.nt_headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT)
            co_return;

        const auto& directory =
            owner.nt_headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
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

        const auto descriptor_count = directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
        for (std::size_t index = 0; index < descriptor_count; ++index) {
            const auto offset = *directory_offset + index * sizeof(IMAGE_IMPORT_DESCRIPTOR);
            IMAGE_IMPORT_DESCRIPTOR descriptor{};
            owner.m_stream->seek(stm_origin::begin, offset);
            if (owner.m_stream->read(&descriptor) != sizeof(descriptor)) {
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

            co_yield imp_desc(owner, offset, *module);
        }
    }

    std::generator<imp> img::imports(hy::img& owner, err* error) {
        if (owner.nt_headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT)
            co_return;

        const auto& directory =
            owner.nt_headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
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
                    static_cast<std::uint32_t>(descriptor.FirstThunk + thunk_index * sizeof(thunk)),
                    *module,
                    std::move(name),
                    ordinal
                );
            }
        }
    }

    std::generator<exp> img::exports(hy::img& owner, err* error) {
        if (owner.nt_headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
            co_return;

        const auto& directory =
            owner.nt_headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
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
        ptr old_base = owner.nt_headers.OptionalHeader.ImageBase;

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

        const auto& opt = owner.nt_headers.OptionalHeader;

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
