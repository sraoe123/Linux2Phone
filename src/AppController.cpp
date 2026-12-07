#include "AppController.h"

#include <algorithm>

AppController::AppController(QObject *parent)
    : QObject(parent)
{
    m_sender.setVolume(static_cast<float>(m_volume) / 100.0F);
    m_senderMonitor.setInterval(500);
    connect(&m_senderMonitor, &QTimer::timeout, this, [this]() {
        if (!m_transmitting || m_sender.running()) {
            return;
        }

        m_capture.stop();
        m_capture.setFrameCallback({});
        m_sender.stop();
        m_connectionState = QStringLiteral("Erro");
        m_statusMessage = QStringLiteral("A transmissão UDP falhou.");
        m_transmitting = false;
        emit connectionStateChanged();
        emit statusMessageChanged();
        emit transmittingChanged();
    });
}

AppController::~AppController()
{
    m_senderMonitor.stop();
    m_capture.stop();
    m_capture.setFrameCallback({});
    m_sender.stop();
}

QString AppController::connectionState() const { return m_connectionState; }
QString AppController::connectionMode() const { return m_connectionMode; }
QString AppController::statusMessage() const { return m_statusMessage; }
QString AppController::targetAddress() const { return m_targetAddress; }
int AppController::volume() const { return m_volume; }
bool AppController::transmitting() const { return m_transmitting; }

void AppController::setMode(const QString &mode)
{
    if (m_transmitting) {
        return;
    }

    if (mode != QStringLiteral("Wi-Fi") && mode != QStringLiteral("USB")) {
        return;
    }

    if (m_connectionMode != mode) {
        m_connectionMode = mode;
        emit connectionModeChanged();
    }
}

void AppController::startTransmission(const QString &host)
{
    if (m_transmitting) {
        return;
    }

    if (m_connectionMode == QStringLiteral("USB")) {
        m_connectionState = QStringLiteral("Indisponível");
        m_statusMessage =
            QStringLiteral("A transmissão USB via ADB ainda não foi implementada.");
        emit connectionStateChanged();
        emit statusMessageChanged();
        return;
    }

    setTargetAddress(host);
    const QString networkError = m_sender.start(host, 50005);
    if (!networkError.isEmpty()) {
        m_connectionState = QStringLiteral("Erro");
        m_statusMessage = networkError;
        emit connectionStateChanged();
        emit statusMessageChanged();
        return;
    }

    m_capture.setFrameCallback([this](const std::vector<float> &samples) {
        m_sender.pushSamples(samples);
    });

    const QString error = m_capture.start();
    if (!error.isEmpty()) {
        m_capture.setFrameCallback({});
        m_sender.stop();
        m_connectionState = QStringLiteral("Erro");
        m_statusMessage = error;
        emit connectionStateChanged();
        emit statusMessageChanged();
        return;
    }

    m_connectionState = QStringLiteral("Transmitindo");
    m_statusMessage = QStringLiteral("Enviando áudio Opus para %1:50005.")
                          .arg(host);
    m_transmitting = true;
    m_senderMonitor.start();
    emit connectionStateChanged();
    emit statusMessageChanged();
    emit transmittingChanged();
}

void AppController::stopTransmission()
{
    if (!m_transmitting) {
        return;
    }

    m_capture.stop();
    m_capture.setFrameCallback({});
    m_sender.stop();
    m_senderMonitor.stop();
    m_connectionState = QStringLiteral("Desconectado");
    m_statusMessage = QStringLiteral("Transmissão interrompida.");
    m_transmitting = false;
    emit connectionStateChanged();
    emit statusMessageChanged();
    emit transmittingChanged();
}

void AppController::setTargetAddress(const QString &address)
{
    const QString trimmed = address.trimmed();
    if (m_targetAddress == trimmed) {
        return;
    }

    m_targetAddress = trimmed;
    emit targetAddressChanged();
}

void AppController::setVolume(int volume)
{
    volume = std::clamp(volume, 0, 100);
    if (m_volume == volume) {
        return;
    }

    m_volume = volume;
    m_sender.setVolume(static_cast<float>(m_volume) / 100.0F);
    emit volumeChanged();
}
