#include <hydra/filestm.hpp>

#include <algorithm>
#include <limits>

namespace hy {
    filestm::filestm(const std::filesystem::path& path, const file_mode mode) {
        auto flags = std::ios::binary;
        switch (mode) {
        case file_mode::read:
            flags |= std::ios::in;
            break;
        case file_mode::read_write:
            flags |= std::ios::in | std::ios::out;
            break;
        case file_mode::write:
            flags |= std::ios::out | std::ios::trunc;
            break;
        }

        m_file.open(path, flags);
        if (!m_file)
            return;

        if (mode == file_mode::write)
            return;

        m_file.seekg(0, std::ios::end);
        const auto end = m_file.tellg();
        if (end >= 0)
            m_length = static_cast<std::size_t>(end);
        m_file.clear();
        m_file.seekg(0, std::ios::beg);
    }

    std::unique_ptr<stm> filestm::clone_move() {
        return std::make_unique<filestm>(std::move(*this));
    }

    bool filestm::is_open() const {
        return m_file.is_open();
    }

    std::size_t filestm::read(std::int8_t* dst, const std::size_t size) {
        if (!m_file || position > m_length)
            return 0;

        const auto count = (std::min)(size, m_length - position);
        m_file.clear();
        m_file.seekg(static_cast<std::streamoff>(position), std::ios::beg);
        m_file.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(count));
        return static_cast<std::size_t>(m_file.gcount());
    }

    std::size_t filestm::write(const std::int8_t* src, const std::size_t size) {
        if (!m_file || position > static_cast<std::size_t>(
            (std::numeric_limits<std::streamoff>::max)())) {
            return 0;
        }

        m_file.clear();
        m_file.seekp(static_cast<std::streamoff>(position), std::ios::beg);
        m_file.write(reinterpret_cast<const char*>(src), static_cast<std::streamsize>(size));
        if (!m_file)
            return 0;

        m_length = (std::max)(m_length, position + size);
        return size;
    }

    std::size_t filestm::seek(const stm_origin origin,
        const std::make_signed_t<std::size_t> offset) {
        std::size_t anchor = 0;
        switch (origin) {
        case stm_origin::begin:
            break;
        case stm_origin::current:
            anchor = position;
            break;
        case stm_origin::end:
            anchor = m_length;
            break;
        }

        if (offset < 0) {
            const auto distance = static_cast<std::size_t>(-offset);
            position = distance > anchor ? 0 : anchor - distance;
        }
        else {
            position = anchor + static_cast<std::size_t>(offset);
        }
        return position;
    }

    std::size_t filestm::length() {
        return m_length;
    }

    bool filestm::flush() {
        m_file.flush();
        return static_cast<bool>(m_file);
    }
}
