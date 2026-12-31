#pragma once
// Pure part of cubays.exp.project (service_project.cpp): the only code that touches a mod's CuProjectSnapshot. A template,
// so that loader/selftest/service_project_selftest.cpp can run it with a core struct that has grown.
#include <cubays/service_project.h>
#include "service_abi_logic.h"

namespace cucu::service::project {

constexpr size_t kSnapshotV1 = 24;   // the first version's size, never sizeof: the core's struct may grow, a built mod's does not

// False: not a snapshot the core filled (too small, or empty).
template <class S>
inline bool readSnapshot(const S* in, uint64_t& activation, uint64_t& revision)
{
    S s{};
    if (!abi::copyIn(in, kSnapshotV1, s) || s.reserved || !s.activation || !s.revision) return false;
    activation = s.activation;
    revision = s.revision;
    return true;
}

template <class S>
inline bool writeSnapshot(S* out, uint64_t activation, uint64_t revision)
{
    if (!abi::sizeOk(out, kSnapshotV1)) return false;
    S s{};
    s.activation = activation;
    s.revision = revision;
    abi::copyOut(out, s);
    return true;
}

} // namespace cucu::service::project
