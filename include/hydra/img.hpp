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
    class img;

    class imp_desc {
        img& m_owner;
        std::size_t m_offset;

        explicit imp_desc(img& owner, const std::size_t offset, std::string module) :
            m_owner(owner),
            m_offset(offset),
            module(std::move(module)) { }

        friend class shim::img;

    public:
        const std::string module;

        err erase() const;
    };

    class tls_dir {
        img& m_owner;

        explicit tls_dir(img& owner) : m_owner(owner) { }

        friend class img;

    public:
        err clear_callbacks();

        std::generator<std::uint32_t> callbacks(err* error);

        inline std::generator<std::uint32_t> callbacks() {
            return callbacks(nullptr);
        }

        std::optional<std::uint32_t> index_rva(err* error);

        inline std::optional<std::uint32_t> index_rva() {
            return index_rva(nullptr);
        }
    };

    class img : public blk {
        std::unique_ptr<stm> m_owned_stream;
        stm* m_stream;
        img_state m_state;
        shim::img m_impl;

        friend class shim::img;
        friend class imp_desc;
        friend class tls_dir;

    public:
        IMAGE_DOS_HEADER dos_header{};
        IMAGE_NT_HEADERS nt_headers{};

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

        err set_entry_point(const std::uint32_t rva) {
            return m_impl.set_entry_point(*this, rva);
        }

        err commit() {
            return m_impl.commit(*this);
        }

        tls_dir tls_directory() { return tls_dir(*this); }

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

        std::generator<imp_desc> import_descriptors(err* error) {
            return m_impl.import_descriptors(*this, error);
        }

        inline std::generator<imp_desc> import_descriptors() {
            return import_descriptors(nullptr);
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
