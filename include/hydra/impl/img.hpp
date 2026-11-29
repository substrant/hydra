#pragma once

#include <hydra/err.hpp>

#include <concepts>
#include <cstdint>
#include <generator>

namespace hy {
    enum class img_state : std::int8_t {
        header = 0,
        flat,
        mapped,
        inherit = -1
    };

    using reloc_writer = std::function<bool(ptr, const void*, std::size_t)>;

    struct seg;
    struct imp;
    struct exp;
    class img;
}

namespace hy::impl {
    template <class T>
    concept ImgImpl = std::default_initializable<T> && requires(
        T& impl,
        hy::img& owner,
        const img_state state,
        err* error
    ) {
        { impl.parse(owner, state) } -> std::same_as<err>;
        { impl.segments(owner, error) } -> std::same_as<std::generator<hy::seg>>;
        { impl.imports(owner, error) } -> std::same_as<std::generator<hy::imp>>;
        { impl.delay_imports(owner, error) } -> std::same_as<std::generator<hy::imp>>;
        { impl.exports(owner, error) } -> std::same_as<std::generator<hy::exp>>;
        { impl.calc_size(owner, state) } -> std::same_as<std::size_t>;
    };
}
