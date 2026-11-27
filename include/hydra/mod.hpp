#pragma once

#include <hydra/nt/hnd.hpp>
#include <hydra/img.hpp>
#include <utility>

namespace hy {
    class proc;

    class mod : public img {
    public:
        const std::optional<std::string> name;
        std::optional<nt::hnd> section_hnd;

        explicit mod(img&& image, std::optional<std::string> name = std::nullopt)
            : img(std::move(image)), name(std::move(name)) {
        }

        explicit mod(proc& proc, nt::hnd sec_hnd, const blk& sec_blk,
            std::optional<std::string> name = std::nullopt);
    };
}
