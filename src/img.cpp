#include <hydra/img.hpp>

namespace hy {
    err imp_desc::erase() const {
        constexpr IMAGE_IMPORT_DESCRIPTOR empty{};
        m_owner.m_stream->seek(stm_origin::begin, m_offset);
        return m_owner.m_stream->write(empty) == sizeof(empty)
            ? STA_SUCCESS
            : STA_PARTIAL_READ;
    }

    err tls_dir::clear_callbacks() {
        return m_owner.m_impl.clear_tls_callbacks(m_owner);
    }

    std::expected<seg, err> img::segment(std::string_view name) {
        auto error = STA_PARTIAL_READ;
        auto generator = segments(&error);

        const auto it = std::ranges::find_if(generator, [&name](const seg& maybe) {
            return name == maybe.name;
        });

        if (it != generator.end())
            return *it;

        return std::unexpected(error);
    }
}
