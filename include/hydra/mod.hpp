#pragma once

#include <hydra/img.hpp>
#include <utility>

namespace hy {
    class mod : public img {
    public:
        const std::string name;

        template <typename... Args>
        explicit mod(std::string name, Args&&... args)
            : img(std::forward<Args>(args)...), name(std::move(name)) {}
    };
}
