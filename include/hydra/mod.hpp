#pragma once

#include <hydra/img.hpp>
#include <utility>

namespace hy {
    class mod : public img {
    public:
        const std::string name;

        explicit mod(std::string name, img&& image)
            : img(std::move(image)), name(std::move(name)) {}
    };
}
