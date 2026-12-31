#include "ExportProtocol.hpp"

#include <diffmonger/util/Message.hpp>
#include <diffmonger/util/Serialisation.hpp>

#include <span>
#include <stdexcept>
#include <string>

namespace diffmonger {

std::vector<std::byte> serialiseExportHeader(ExportHeader const &header)
{
    auto const body = serialisation::encode(header);

    if (body.size() > ExportHeader::maxSize)
        throw std::runtime_error(
            "export-repository: the header of node "
            + std::to_string(header.node.value) + " is too large");

    // As ioutil::writeSizePrefixedMessage() writes it, but as bytes: export
    // has them ready before it starts the import command.
    return serialisation::encode(std::span<std::byte const>(body));
}

ExportHeader readExportHeader(FdOwner const &fd)
{
    std::vector<std::byte> body;
    try
    {
        body = ioutil::readSizePrefixedMessage(fd, ExportHeader::maxSize);
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(
            std::string("snapshot-import: no valid header on standard input (")
            + e.what() + "); is the other end export-repository, of the same "
            "version of diffmonger?");
    }

    try
    {
        return serialisation::decodeExactly<ExportHeader>(body);
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(
            std::string("snapshot-import: invalid header (") + e.what() + ")");
    }
}

}
