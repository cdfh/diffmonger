#ifndef DIFFMONGER_ZFS_DRIVER_HPP
#define DIFFMONGER_ZFS_DRIVER_HPP

#include "BackendDriver.hpp"
#include "ExternalCommand.hpp"
#include "zfs.hpp"

#include <memory>
#include <string>
#include <vector>

namespace diffmonger {

class ZfsBackendDriver : public BackendDriver
{
public:
    struct RepositoryParams
    {
        bool raw = false;
    };

    struct DriverArguments
    {
        std::unique_ptr<ExternalCommand> zfsCommand; // the driver's zfs-cmd (design.md §4.12)
        std::string datasetName{};
        std::vector<std::string> receive0_args{};   // initial-receive-args
        std::vector<std::string> receiven_args{};   // receive-args
    };

    static std::unique_ptr<BackendDriver> create(RepositoryParams, DriverArguments);
};

}
#endif
