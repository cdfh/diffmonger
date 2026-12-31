#include "Parameters.hpp"

namespace diffmonger::driver {

using documenter::Roff;
using documenter::param;

InitParameters::InitParameters(Command &command)
    : raw(command.emplaceParameter<Boolean>(
          Parameter::Defaulted{{"false"}}, "raw",
          "If true, then every zfs send is raw (zfs send \\-w), and " + documenter::italic("blob")
          + " holds the stream as zfs stores it: for a ZFS-encrypted dataset, still "
          "encrypted by ZFS. Kept for the repository's lifetime."))
{}

namespace {
// zfs-cmd=, of every command that runs zfs. Given with each, not kept in
// initargs: where zfs is, and how it is reached, belong to the host the
// command runs on (design.md §3.1, §4.12).
CommandParameter<Parameter::Defaulted> zfsCommand(Command &command)
{
    return {command, "zfs-cmd",
            "The command run in place of zfs, given as a vector (for example "
            + Roff::escape("sudo " + parser::another("-n") + " " + parser::another("zfs"))
            + "): every zfs command is run as it, followed by the "
            "arguments zfs would be given, with zfs's standard input, output and error, and "
            "the repository's lock descriptor. It must behave as zfs would.",
            Parameter::Defaulted{{"zfs"}}};
}
}

RunParameters::RunParameters(Command &command)
    : dataset(command.emplaceParameter<Dataset>(
          "dataset",
          "The ZFS dataset: the one snapshotted, or received into.")),
      zfsCmd(zfsCommand(command)),
      receiveArgs(command.emplaceParameter<DefaultedVector>(
          Parameter::Defaulted{{"-u"}}, "receive-args",
          "Arguments added to every zfs receive.")),
      initialReceiveArgs(command.emplaceParameter<OptionalVector>(
          "initial-receive-args",
          "Like " + param(receiveArgs) + ", but for the first zfs receive only; "
          + param(receiveArgs) + " by default."))
{}

std::unique_ptr<BackendDriver> RunParameters::create(InitParams const &initParams) const
{
    return ZfsBackendDriver::create(
        initParams,
        ZfsBackendDriver::DriverArguments{
            .zfsCommand = zfsCmd.get(),
            .datasetName = dataset.get(),
            .receive0_args = initialReceiveArgs.get().value_or(receiveArgs.get()),
            .receiven_args = receiveArgs.get()});
}

OptionalRunParameters::OptionalRunParameters(Command &command, Roff const &datasetFor)
    : dataset(command.emplaceParameter<Dataset>("dataset", datasetFor)),
      zfsCmd(zfsCommand(command))
{}

std::unique_ptr<BackendDriver> OptionalRunParameters::create(InitParams const &initParams) const
{
    return ZfsBackendDriver::create(
        initParams,
        ZfsBackendDriver::DriverArguments{
            .zfsCommand = zfsCmd.get(),
            .datasetName = dataset.get().value(),
            .receive0_args = {},
            .receiven_args = {}});
}

}
