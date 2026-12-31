#ifndef DIFFMONGER_DRIVERS_ZFS_PARAMETERS_HPP
#define DIFFMONGER_DRIVERS_ZFS_PARAMETERS_HPP

/*
 * The zfs driver's parameters, for the command line of diffmonger-zfs
 * ({concept:driver-per-build}, design.md §4.14). Each driver has a header of
 * this name in its own directory, declaring the same names in
 * diffmonger::driver; the command line, compiled once per driver, includes
 * the build's (CommandLineInterface.cpp).
 */

#include "CommandParameter.hpp"
#include "Driver.hpp"
#include "ZfsDriver.hpp"

#include <diffmonger/util/parser/Documenter.hpp>
#include <diffmonger/util/Uuid.hpp>
#include <diffmonger/util/array.hpp>

#include <memory>
#include <string>
#include <vector>

namespace diffmonger::driver {

/** The summary on the build's top-level help page. */
inline constexpr std::string_view summary = "diffmonger for ZFS datasets";

/**
 * What the driver's version text is (BackendDriver::version()), for the
 * page of dump-backend-versions.
 */
inline constexpr std::string_view backendVersionText = "for ZFS, the output of zfs --version";

/**
 * The zfs driver's argument grammar (design.md §3.1), second in initargs: the
 * syntax of its init parameters, raw. A new identifier whenever they change,
 * the parameters of the earlier grammar kept to read the initargs it wrote.
 * 45ef5f45-8091-40f1-90af-bcae88e781e8.
 */
inline constexpr Uuid grammar{
    make_array_cast<std::byte>(0x45,0xef,0x5f,0x45,0x80,0x91,0x40,0xf1,
                               0x90,0xaf,0xbc,0xae,0x88,0xe7,0x81,0xe8)};

/** The values of the driver's init parameters (design.md §4.13). */
using InitParams = ZfsBackendDriver::RepositoryParams;

/**
 * The driver's init parameters, of grammar, declared on a command: on init,
 * and on the command that parses initargs (design.md §3.1).
 */
struct InitParameters
{
    using Boolean = parameter::DocumentedParameterHelper<Parameter::Defaulted, bool,
                                               parameter::Scalar, parameter::Boolean>;
    Boolean &raw;

    explicit InitParameters(Command &command);

    InitParams get() const { return {.raw = raw.get()}; }
};

/**
 * The driver's run parameters (design.md §3.1, §4.12), given with each
 * command that uses the backend and never kept, declared on snapshot,
 * snapshot-import and restore. discard has OptionalRunParameters.
 */
struct RunParameters
{
    /** dataset=, as given: only its value form is its own. */
    struct DatasetName
    {
        auto process(auto &&x) const { return std::forward<decltype(x)>(x); }
    };

    using Dataset = parameter::DocumentedParameterHelper<Parameter::Required, std::string,
                                               parameter::Scalar, DatasetName>;
    using DefaultedVector = parameter::DocumentedParameterHelper<Parameter::Defaulted,
                                                       std::vector<std::string>,
                                                       parameter::Vector>;
    using OptionalVector = parameter::DocumentedParameterHelper<Parameter::Optional,
                                                      std::vector<std::string>,
                                                      parameter::Vector>;
    Dataset &dataset;
    CommandParameter<Parameter::Defaulted> zfsCmd;  // the command run as zfs (design.md §4.12)
    DefaultedVector &receiveArgs;
    OptionalVector &initialReceiveArgs;

    explicit RunParameters(Command &command);

    /** The driver, for the repository whose init parameters are given. */
    std::unique_ptr<BackendDriver> create(InitParams const &initParams) const;
};

/**
 * The run parameters of a command that needs no dataset and may be given one,
 * into which it receives nothing: discard (design.md §8.16).
 */
struct OptionalRunParameters
{
    using Dataset = parameter::DocumentedParameterHelper<Parameter::Optional, std::string,
                                               parameter::Scalar, RunParameters::DatasetName>;
    Dataset &dataset;
    CommandParameter<Parameter::Defaulted> zfsCmd;  // as RunParameters::zfsCmd

    /** datasetFor is dataset='s documentation: what the command does with it. */
    OptionalRunParameters(Command &command, documenter::Roff const &datasetFor);

    /** Whether a dataset was given. */
    bool given() const { return dataset.get().has_value(); }

    /** The driver; given() must hold. */
    std::unique_ptr<BackendDriver> create(InitParams const &initParams) const;
};

inline std::string valueForm(RunParameters::DatasetName const &) { return "<dataset>"; }

}

#endif
