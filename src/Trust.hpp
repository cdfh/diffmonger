#ifndef DIFFMONGER_TRUST_HPP
#define DIFFMONGER_TRUST_HPP

#include "RepositoryStructure.hpp"
#include "BackendDriver.hpp"

namespace diffmonger::trust {

std::optional<RepositoryStructure::Breadcrumb> maybeUpdateBreadcrumb(
    RepositoryStructure const &repositoryStructure,
    RepositoryStructure::Breadcrumb const &breadcrumb,
    RepositoryStructure::NodeEntry const &candidate,
    RepositoryStructure::timestamp_t::duration
    const min_time_between_snapshots,
    RepositoryStructure::timestamp_t::clock::time_point const &now);

}
#endif
