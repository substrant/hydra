#pragma once

#include <hydra/stm.hpp>

#include <filesystem>
#include <fstream>

namespace hy {
    enum class file_mode : std::uint8_t {
        read,
        read_write,
        write
    };

    class filestm final : public stm {
        std::fstream m_file;
        std::size_t m_length = 0;

    public:
        using stm::read;
        using stm::write;

        explicit filestm(const std::filesystem::path& path, file_mode mode = file_mode::read);

        filestm(filestm&&) noexcept = default;
        filestm& operator=(filestm&&) noexcept = default;

        std::unique_ptr<stm> clone_move() override;

        [[nodiscard]] bool is_open() const;

        [[nodiscard]] std::size_t read(std::int8_t* dst, std::size_t size) override;

        [[nodiscard]] std::size_t write(const std::int8_t* src, std::size_t size) override;

        std::size_t seek(stm_origin origin,
            std::make_signed_t<std::size_t> offset = 0) override;

        std::size_t length() override;

        bool flush();
    };
}
