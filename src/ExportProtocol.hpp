#ifndef DIFFMONGER_EXPORT_PROTOCOL_HPP
#define DIFFMONGER_EXPORT_PROTOCOL_HPP

#include "Formats.hpp"

#include <diffmonger/util/FdOwner.hpp>

#include <cstddef>
#include <vector>

namespace diffmonger {

/*
 * The export–import protocol (design.md §8.5, {concept:import-receives}).
 * For each node, export writes on import's standard input the header
 * (ExportHeader, Formats.hpp), framed by ioutil::writeSizePrefixedMessage(),
 * then the node's backend stream, decrypted, to EOF.
 */

/** The header, length prefix included, as export writes it. */
std::vector<std::byte> serialiseExportHeader(ExportHeader const &header);

/**
 * Reads exactly the header from fd, with read(2): nothing past it is
 * consumed, so the backend stream that follows can be handed on unread.
 * Throws on anything that is not a header of this protocol.
 */
ExportHeader readExportHeader(FdOwner const &fd);

}

#endif
