#pragma once

#include <hydra/err.hpp>

#include <concepts>
#include <cstdint>
#include <generator>
#include <optional>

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
    class imp_desc;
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
        { impl.set_entry_point(owner, std::uint32_t{}) } -> std::same_as<err>;
        { impl.commit(owner) } -> std::same_as<err>;
        { impl.clear_tls_callbacks(owner) } -> std::same_as<err>;
        { impl.tls_callbacks(owner, error) } -> std::same_as<std::generator<std::uint32_t>>;
        { impl.tls_index_rva(owner, error) } -> std::same_as<std::optional<std::uint32_t>>;
        { impl.segments(owner, error) } -> std::same_as<std::generator<hy::seg>>;
        { impl.imports(owner, error) } -> std::same_as<std::generator<hy::imp>>;
        { impl.import_descriptors(owner, error) } -> std::same_as<std::generator<hy::imp_desc>>;
        { impl.exports(owner, error) } -> std::same_as<std::generator<hy::exp>>;
        { impl.calc_size(owner, state) } -> std::same_as<std::size_t>;
    };
}
