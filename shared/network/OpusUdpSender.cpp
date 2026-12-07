#include "OpusUdpSender.h"

#include <opus/opus.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <algorithm>
#include <cstring>
#include <random>
#include <string>

#include "shared/common/AudioConfig.h"

namespace {

constexpr std::uint32_t opusCodecId = 1;
constexpr std::size_t opusMaximumPacketSize = 4000;
constexpr std::size_t maximumUdpPayload = 65507;

std::uint64_t monotonicTimestampUs()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

} // namespace

OpusUdpSender::~OpusUdpSender()
{
    stop();
}

QString OpusUdpSender::start(const QString &host, std::uint16_t port)
{
    if (m_running.load()) {
        return {};
    }
    if (m_worker.joinable()) {
        stop();
    }

    const std::string hostname = host.trimmed().toStdString();
    if (hostname.empty() || port == 0) {
        return QStringLiteral("Informe um endereço IP e uma porta válidos.");
    }

    const std::string service = std::to_string(port);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    addrinfo *addresses = nullptr;
    const int lookupResult =
        getaddrinfo(hostname.c_str(), service.c_str(), &hints, &addresses);
    if (lookupResult != 0) {
        return QStringLiteral("Endereço do dispositivo inválido: %1")
            .arg(QString::fromLocal8Bit(gai_strerror(lookupResult)));
    }

    int socketFd = -1;
    std::vector<std::uint8_t> address;
    for (addrinfo *candidate = addresses; candidate; candidate = candidate->ai_next) {
        socketFd = ::socket(candidate->ai_family, candidate->ai_socktype,
                            candidate->ai_protocol);
        if (socketFd < 0) {
            continue;
        }

        address.resize(candidate->ai_addrlen);
        std::memcpy(address.data(), candidate->ai_addr, candidate->ai_addrlen);
        break;
    }
    freeaddrinfo(addresses);

    if (socketFd < 0) {
        return QStringLiteral("Não foi possível criar o socket UDP.");
    }

    int opusError = OPUS_OK;
    OpusEncoder *encoder = opus_encoder_create(
        linux2phone::AudioConfig::sampleRate,
        linux2phone::AudioConfig::channels,
        OPUS_APPLICATION_AUDIO,
        &opusError);
    if (!encoder || opusError != OPUS_OK) {
        if (encoder) {
            opus_encoder_destroy(encoder);
        }
        ::close(socketFd);
        return QStringLiteral("Não foi possível inicializar o codificador Opus.");
    }

    opusError = opus_encoder_ctl(encoder, OPUS_SET_BITRATE(128000));
    if (opusError == OPUS_OK) {
        opusError = opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(5));
    }
    if (opusError != OPUS_OK) {
        opus_encoder_destroy(encoder);
        ::close(socketFd);
        return QStringLiteral("Não foi possível configurar o codificador Opus.");
    }

    m_socket = socketFd;
    m_encoder = encoder;
    m_address = std::move(address);
    std::random_device random;
    m_sessionId = (static_cast<std::uint32_t>(random()) << 16)
        ^ static_cast<std::uint32_t>(random());
    m_sequenceNumber = 0;

    m_running = true;
    m_worker = std::thread([this]() { processQueue(); });
    return {};
}

void OpusUdpSender::stop()
{
    m_running = false;
    m_condition.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }

    if (m_socket >= 0) {
        ::close(m_socket);
        m_socket = -1;
    }
    if (m_encoder) {
        opus_encoder_destroy(m_encoder);
        m_encoder = nullptr;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_queue.clear();
}

void OpusUdpSender::pushSamples(std::span<const float> interleavedSamples)
{
    if (!m_running.load() || interleavedSamples.empty()) {
        return;
    }

    std::vector<float> samples(interleavedSamples.begin(), interleavedSamples.end());
    const float volume = m_volume.load();
    for (float &sample : samples) {
        sample *= volume;
    }
    if (samples.size() % linux2phone::AudioConfig::channels != 0) {
        samples.pop_back();
    }
    if (samples.empty()) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_queue.size() == queueLimit) {
            m_queue.pop_front();
        }
        m_queue.push_back(std::move(samples));
    }
    m_condition.notify_one();
}

void OpusUdpSender::setVolume(float volume)
{
    m_volume = std::clamp(volume, 0.0F, 1.0F);
}

bool OpusUdpSender::running() const
{
    return m_running.load();
}

void OpusUdpSender::processQueue()
{
    constexpr std::size_t samplesPerFrame =
        linux2phone::AudioConfig::frameSize * linux2phone::AudioConfig::channels;
    std::vector<float> pending;
    pending.reserve(samplesPerFrame * 4);
    std::vector<std::uint8_t> encoded(opusMaximumPacketSize);

    while (true) {
        std::vector<float> samples;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_condition.wait(lock, [this]() {
                return !m_running.load() || !m_queue.empty();
            });
            if (!m_queue.empty()) {
                samples = std::move(m_queue.front());
                m_queue.pop_front();
            } else if (!m_running.load()) {
                break;
            }
        }

        if (samples.empty()) {
            continue;
        }
        pending.insert(pending.end(), samples.begin(), samples.end());

        while (pending.size() >= samplesPerFrame) {
            const int encodedSize = opus_encode_float(
                m_encoder,
                pending.data(),
                static_cast<int>(linux2phone::AudioConfig::frameSize),
                encoded.data(),
                static_cast<opus_int32>(encoded.size()));
            pending.erase(pending.begin(), pending.begin() + samplesPerFrame);
            if (encodedSize < 0
                || static_cast<std::size_t>(encodedSize)
                    + linux2phone::AudioProtocol::headerSize > maximumUdpPayload) {
                continue;
            }

            const auto packet = m_protocol.encode(
                m_sessionId,
                m_sequenceNumber++,
                monotonicTimestampUs(),
                std::span<const std::uint8_t>(
                    encoded.data(), static_cast<std::size_t>(encodedSize)),
                opusCodecId);

            const auto *destination =
                reinterpret_cast<const sockaddr *>(m_address.data());
            const auto sent = sendto(
                m_socket,
                packet.data(),
                packet.size(),
                0,
                destination,
                static_cast<socklen_t>(m_address.size()));
            if (sent < 0 || static_cast<std::size_t>(sent) != packet.size()) {
                m_running = false;
                std::lock_guard<std::mutex> lock(m_mutex);
                m_queue.clear();
                break;
            }
        }
    }

}
