#ifndef DIFFMONGER_UTIL_MESSAGE_HPP
#define DIFFMONGER_UTIL_MESSAGE_HPP

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/Serialisation.hpp>

#include <cstddef>
#include <span>
#include <vector>

namespace diffmonger::ioutil
{

void writeSizePrefixedMessage(FdOwner const &fd, std::span<std::byte const> message);

// Reads nothing past the message, so that whatever follows it on fd can be
// handed on unread.
std::vector<std::byte> readSizePrefixedMessage(FdOwner const &fd,
                                               serialisation::DefaultSize maxSize);

}

#endif
