#ifndef DIFFMONGER_DRIVER_HPP
#define DIFFMONGER_DRIVER_HPP

/*
 * What the core needs of the build's backend driver ({concept:driver-per-build},
 * design.md §4.14). diffmonger is built once per driver: the core,
 * libdiffmonger, is compiled without any, and declares here what it needs;
 * libdiffmonger-<driver>, the driver and the command line compiled for it,
 * defines it. Everything else of the driver the core reaches through a
 * BackendDriver, which the command line makes.
 */

#include "BackendDriver.hpp"

#include <diffmonger/util/Uuid.hpp>
#include <diffmonger/util/array.hpp>

#include <array>
#include <memory>
#include <string>
#include <string_view>

namespace diffmonger {

/**
 * A backend driver as every build knows it: its name, which names its build,
 * diffmonger-<name>; and its identifier, second in diffmonger-version
 * (design.md §3.1), naming the driver and the version of its part of the
 * protocol (its encodings), so a new one whenever they change.
 */
struct DriverIdentity
{
    std::string_view name;
    Uuid identifier;
};

/**
 * Every driver diffmonger has, the table by which a build refuses another's
 * repository naming that build (design.md §4.0).
 */
namespace drivers {
// e37cfbbe-3516-af29-f426-7ec1df50c161.
inline constexpr DriverIdentity zfs{
    "zfs",
    Uuid{make_array_cast<std::byte>(0xe3,0x7c,0xfb,0xbe,0x35,0x16,0xaf,0x29,
                                    0xf4,0x26,0x7e,0xc1,0xdf,0x50,0xc1,0x61)}};

inline constexpr std::array all{&zfs};

/** The driver an identifier names, if it is one of all. */
inline DriverIdentity const *find(Uuid const &identifier)
{
    for (DriverIdentity const *const d: all)
        if (d->identifier == identifier)
            return d;
    return nullptr;
}
}

namespace driver {

/** The build's driver, one of drivers::all. */
extern DriverIdentity const &identity;

/**
 * A snapshot identifier decoded, without verifying that the snapshot exists,
 * from what SnapshotId::encoded() gave: the one decoder, which needs no
 * BackendDriver, so that list-nodes, which has no dataset, can show its
 * pretty() (design.md §8.3). Throws std::runtime_error if the encoding is
 * malformed.
 */
std::unique_ptr<BackendDriver::SnapshotId>
snapshotId(BackendDriver::SnapshotId::Encoded const &encoded);

}

/** The program's name in everything it prints, never argv[0]. */
inline std::string programName()
{
    return "diffmonger-" + std::string(driver::identity.name);
}

}

#endif
