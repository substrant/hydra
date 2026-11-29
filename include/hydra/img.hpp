#pragma once

#include <hydra/ost.hpp>
#include <hydra/stm.hpp>

#ifdef HY_OS_NT
#   include <hydra/impl/img_nt.hpp>
#else
#   error Unsupported platform
#endif

#include <expected>
#include <memory>
#include <string>
#include <string_view>

namespace hy {
    class img : public blk {
        std::unique_ptr<stm> m_owned_stream;
        stm* m_stream;
        img_state m_state;
        shim::img m_impl;

        friend class shim::img;

    public:
        explicit img(stm& stream, const img_state state) :
            m_stream(&stream),
            m_state(state) { }

        explicit img(stm&& stream, const img_state state) :
            m_owned_stream(stream.clone_move()),
            m_stream(m_owned_stream.get()),
            m_state(state) { }

        err parse(const img_state state = img_state::inherit) {
            return m_impl.parse(*this, state);
        }

        std::size_t calc_size(const img_state state) {
            return m_impl.calc_size(*this, state);
        }

        inline std::size_t calc_size() {
            return calc_size(img_state::inherit);
        }

        std::generator<seg> segments(err* error) {
            return m_impl.segments(*this, error);
        }

        inline std::generator<seg> segments() {
            return segments(nullptr);
        }

        std::generator<imp> imports(err* error) {
            return m_impl.imports(*this, error);
        }

        inline std::generator<imp> imports() {
            return imports(nullptr);
        }

        std::generator<imp> delay_imports(err* error) {
            return m_impl.delay_imports(*this, error);
        }

        inline std::generator<imp> delay_imports() {
            return delay_imports(nullptr);
        }

        std::generator<exp> exports(err* error) {
            return m_impl.exports(*this, error);
        }

        inline std::generator<exp> exports() {
            return exports(nullptr);
        }

        std::expected<seg, err> segment(std::string_view name);

        // todo: this implementation is bad
        err reloc(const ptr new_base, const reloc_writer& writer = {}) {
            return m_impl.reloc(*this, new_base, writer);
        }
    };

    static_assert(impl::ImgImpl<shim::img>);
}
