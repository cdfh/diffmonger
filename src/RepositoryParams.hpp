#ifndef DIFFMONGER_REPOSITORYPARAMS_HPP
#define DIFFMONGER_REPOSITORYPARAMS_HPP

namespace diffmonger {

struct InitArgs;

/**
 * The core's parameters that initargs give (design.md §3.1); the driver's
 * are the command line's to read (driver::InitParameters).
 */
struct RepositoryParams
{
    bool encryption;
};

/**
 * The core's parameters of initargs, parsed with the build's grammars, the
 * core's and the driver's (design.md §3.1): defined by the command line, in
 * libdiffmonger-<driver> (Driver.hpp). Throws std::runtime_error if a grammar
 * is not one this build knows or the arguments do not parse.
 */
RepositoryParams repositoryParams(InitArgs const &initArgs);

}

#endif
