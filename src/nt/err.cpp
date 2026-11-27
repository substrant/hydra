#include <hydra/nt/err.hpp>

thread_local NTSTATUS hy::nt::last_status = STATUS_SUCCESS;
