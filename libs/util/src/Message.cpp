#include <diffmonger/util/Message.hpp>

#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/Serialisation.hpp>

#include <array>
#include <stdexcept>
#include <string>

namespace diffmonger::ioutil
{

using MessageSize = serialisation::DefaultSize;

void writeSizePrefixedMessage(FdOwner const &fd, std::span<std::byte const> const message)
{
    write(fd, serialisation::encode(message));
}

std::vector<std::byte> readSizePrefixedMessage(FdOwner const &fd, MessageSize const maxSize)
{
    std::array<std::byte, sizeof(MessageSize)> sizeBytes;
    auto const got = readBytes(fd, sizeBytes);
    if (got == 0)
        throw std::runtime_error("End of input where a message was expected");
    if (got != sizeBytes.size())
        throw std::runtime_error("Message cut short");

    auto const size = serialisation::Deserialiser{sizeBytes}.deserialise<MessageSize>();
    if (size > maxSize)
        throw std::runtime_error(
            "Message of " + std::to_string(size) + " bytes, above the limit of "
            + std::to_string(maxSize));

    std::vector<std::byte> message(size);
    readBytesExact(fd, message, "Message cut short");
    return message;
}

}
