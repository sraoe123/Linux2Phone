#include "shared/network/AudioProtocol.h"
#include "shared/network/OpusUdpSender.h"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cmath>
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <span>
#include <vector>

namespace {

bool testProtocolRoundTrip()
{
    linux2phone::AudioProtocol protocol;
    const std::vector<std::uint8_t> payload{1, 2, 3, 4};
    const auto packet = protocol.encode(17, 42, 123456, payload, 1);

    linux2phone::AudioProtocol::PacketHeader header{};
    std::span<const std::uint8_t> decodedPayload;
    if (!protocol.decode(packet, header, decodedPayload)) {
        return false;
    }

    return header.sessionId == 17
        && header.sequenceNumber == 42
        && header.timestampUs == 123456
        && header.codec == 1
        && decodedPayload.size() == payload.size()
        && std::equal(decodedPayload.begin(), decodedPayload.end(), payload.begin());
}

bool testOpusUdpSend()
{
    const int receiver = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (receiver < 0) {
        return false;
    }

    sockaddr_in localAddress{};
    localAddress.sin_family = AF_INET;
    localAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    localAddress.sin_port = 0;
    if (bind(receiver, reinterpret_cast<sockaddr *>(&localAddress),
             sizeof(localAddress)) < 0) {
        ::close(receiver);
        return false;
    }

    socklen_t addressLength = sizeof(localAddress);
    if (getsockname(receiver, reinterpret_cast<sockaddr *>(&localAddress),
                    &addressLength) < 0) {
        ::close(receiver);
        return false;
    }

    OpusUdpSender sender;
    const QString startError = sender.start(
        QStringLiteral("127.0.0.1"), ntohs(localAddress.sin_port));
    if (!startError.isEmpty()) {
        std::cerr << startError.toStdString() << '\n';
        ::close(receiver);
        return false;
    }

    std::vector<float> audio(960 * 2);
    for (std::size_t frame = 0; frame < 960; ++frame) {
        const float sample = 0.2F * std::sin(
            static_cast<float>(frame) * 2.0F * 3.14159265F * 440.0F / 48000.0F);
        audio[frame * 2] = sample;
        audio[frame * 2 + 1] = sample;
    }
    sender.pushSamples(audio);

    pollfd descriptor{receiver, POLLIN, 0};
    if (poll(&descriptor, 1, 2000) <= 0) {
        sender.stop();
        ::close(receiver);
        return false;
    }

    std::uint8_t bytes[2048];
    const auto received = recv(receiver, bytes, sizeof(bytes), 0);
    sender.stop();
    ::close(receiver);
    if (received <= 0) {
        return false;
    }

    linux2phone::AudioProtocol protocol;
    linux2phone::AudioProtocol::PacketHeader header{};
    std::span<const std::uint8_t> payload;
    return protocol.decode(
            std::span<const std::uint8_t>(bytes, static_cast<std::size_t>(received)),
            header,
            payload)
        && header.codec == 1
        && header.sequenceNumber == 0
        && !payload.empty();
}

} // namespace

int main()
{
    if (!testProtocolRoundTrip()) {
        std::cerr << "Audio protocol round-trip test failed\n";
        return 1;
    }
    if (!testOpusUdpSend()) {
        std::cerr << "Opus UDP send test failed\n";
        return 1;
    }
    return 0;
}
