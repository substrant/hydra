#include <hydra/mod.hpp>

#include <hydra/proc.hpp>
#include <hydra/procstm.hpp>

namespace hy {
    mod::mod(
        proc& proc, nt::hnd sec_hnd, const blk& sec_blk,
        std::optional<std::string> name
    ) : img(procstm(proc, sec_blk), img_state::mapped),
        name(std::move(name)),
        section_hnd(std::move(sec_hnd)) {}
}
