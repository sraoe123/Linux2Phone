package com.linux2phone;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.media.MediaCodec;
import android.media.MediaFormat;
import android.util.Log;

import java.io.IOException;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetSocketAddress;
import java.net.SocketException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Consumer;

final class UdpAudioReceiver {
    private static final String TAG = "UdpAudioReceiver";
    private static final int PORT = 50005;
    private static final int MAGIC = 0x4C325048;
    private static final int HEADER_SIZE = 28;
    private static final int MAX_OPUS_PAYLOAD = 1275;
    private static final int SAMPLE_RATE = 48000;
    private static final int CHANNELS = 2;
    private static final int FRAME_SIZE = SAMPLE_RATE / 50;
    private static final long FRAME_DURATION_US = 20000L;

    private final Consumer<String> statusCallback;
    private final AtomicBoolean running = new AtomicBoolean(false);
    private volatile DatagramSocket socket;
    private Thread worker;

    UdpAudioReceiver(Consumer<String> statusCallback) {
        this.statusCallback = statusCallback;
    }

    boolean isRunning() {
        return running.get();
    }

    void start() {
        if (!running.compareAndSet(false, true)) {
            return;
        }

        worker = new Thread(this::receiveLoop, "Linux2Phone-UDP");
        worker.start();
    }

    void stop() {
        running.set(false);
        DatagramSocket currentSocket = socket;
        if (currentSocket != null) {
            currentSocket.close();
        }

        Thread currentWorker = worker;
        if (currentWorker != null && currentWorker != Thread.currentThread()) {
            try {
                currentWorker.join(1000);
            } catch (InterruptedException exception) {
                Thread.currentThread().interrupt();
            }
        }
        worker = null;
    }

    private void receiveLoop() {
        MediaCodec decoder = null;
        AudioTrack audioTrack = null;
        int activeSession = 0;
        int lastSequence = 0;
        boolean hasSession = false;
        long presentationTimeUs = 0;

        try (DatagramSocket receiver = new DatagramSocket(null)) {
            socket = receiver;
            receiver.setReuseAddress(true);
            receiver.bind(new InetSocketAddress(PORT));
            receiver.setSoTimeout(500);
            statusCallback.accept("A escutar na porta UDP 50005.");

            byte[] packetBytes = new byte[HEADER_SIZE + MAX_OPUS_PAYLOAD];
            while (running.get()) {
                DatagramPacket datagram = new DatagramPacket(
                        packetBytes, packetBytes.length);
                try {
                    receiver.receive(datagram);
                } catch (java.net.SocketTimeoutException ignored) {
                    continue;
                }

                Packet packet = parsePacket(
                        datagram.getData(), datagram.getLength());
                if (packet == null) {
                    continue;
                }

                if (!hasSession || packet.sessionId != activeSession) {
                    releasePlayback(decoder, audioTrack);
                    decoder = createDecoder();
                    audioTrack = createAudioTrack();
                    activeSession = packet.sessionId;
                    lastSequence = packet.sequenceNumber;
                    hasSession = true;
                    presentationTimeUs = 0;
                    statusCallback.accept("Recebendo áudio Opus.");
                } else {
                    int sequenceDelta = packet.sequenceNumber - lastSequence;
                    if (sequenceDelta <= 0) {
                        continue;
                    }
                    lastSequence = packet.sequenceNumber;
                }

                decodePacket(decoder, audioTrack, packet, presentationTimeUs);
                presentationTimeUs += FRAME_DURATION_US;
            }
        } catch (SocketException exception) {
            if (running.get()) {
                statusCallback.accept("Não foi possível abrir a porta UDP 50005: "
                        + exception.getMessage());
            }
        } catch (IOException | IllegalStateException exception) {
            if (running.get()) {
                Log.e(TAG, "Failed to receive or decode audio", exception);
                statusCallback.accept("Erro ao receber ou descodificar áudio: "
                        + exception);
            }
        } finally {
            running.set(false);
            socket = null;
            releasePlayback(decoder, audioTrack);
        }
    }

    private Packet parsePacket(byte[] bytes, int length) {
        if (length < HEADER_SIZE || length > HEADER_SIZE + MAX_OPUS_PAYLOAD) {
            return null;
        }

        ByteBuffer header = ByteBuffer.wrap(bytes, 0, length)
                .order(ByteOrder.LITTLE_ENDIAN);
        int magic = header.getInt();
        int sessionId = header.getInt();
        int sequence = header.getInt();
        header.getLong();
        int payloadSize = header.getInt();
        int codec = header.getInt();

        if (magic != MAGIC
                || codec != 1
                || payloadSize <= 0
                || payloadSize > MAX_OPUS_PAYLOAD
                || payloadSize != length - HEADER_SIZE) {
            return null;
        }

        return new Packet(bytes, sessionId, sequence, payloadSize);
    }

    private MediaCodec createDecoder() throws IOException {
        MediaFormat format = MediaFormat.createAudioFormat(
                "audio/opus", SAMPLE_RATE, CHANNELS);
        format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, MAX_OPUS_PAYLOAD);
        format.setByteBuffer("csd-0", ByteBuffer.wrap(createOpusHead()));
        format.setByteBuffer("csd-1", createLongBuffer(0));
        format.setByteBuffer("csd-2", createLongBuffer(80_000_000L));

        MediaCodec codec = MediaCodec.createDecoderByType("audio/opus");
        codec.configure(format, null, null, 0);
        codec.start();
        return codec;
    }

    private ByteBuffer createLongBuffer(long value) {
        ByteBuffer buffer = ByteBuffer.allocate(Long.BYTES)
                .order(ByteOrder.nativeOrder());
        buffer.putLong(value);
        buffer.flip();
        return buffer;
    }

    private byte[] createOpusHead() {
        return new byte[] {
                'O', 'p', 'u', 's', 'H', 'e', 'a', 'd',
                1, 2,
                0, 0,
                (byte) 0x80, (byte) 0xBB, 0, 0,
                0, 0,
                0
        };
    }

    private AudioTrack createAudioTrack() {
        int channelMask = AudioFormat.CHANNEL_OUT_STEREO;
        int bufferSize = AudioTrack.getMinBufferSize(
                SAMPLE_RATE, channelMask, AudioFormat.ENCODING_PCM_16BIT);
        if (bufferSize <= 0) {
            throw new IllegalStateException("Formato PCM não suportado pelo dispositivo.");
        }

        AudioTrack track = new AudioTrack.Builder()
                .setAudioAttributes(new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build())
                .setAudioFormat(new AudioFormat.Builder()
                        .setSampleRate(SAMPLE_RATE)
                        .setChannelMask(channelMask)
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .build())
                .setBufferSizeInBytes(Math.max(
                        bufferSize, FRAME_SIZE * CHANNELS * 2 * 2))
                .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build();
        track.play();
        return track;
    }

    private void decodePacket(
            MediaCodec decoder,
            AudioTrack audioTrack,
            Packet packet,
            long presentationTimeUs) {
        int inputIndex = decoder.dequeueInputBuffer(10000);
        if (inputIndex < 0) {
            return;
        }

        ByteBuffer input = decoder.getInputBuffer(inputIndex);
        if (input == null || input.capacity() < packet.payloadSize) {
            decoder.queueInputBuffer(inputIndex, 0, 0, presentationTimeUs, 0);
            return;
        }
        input.clear();
        input.put(packet.bytes, HEADER_SIZE, packet.payloadSize);
        decoder.queueInputBuffer(
                inputIndex, 0, packet.payloadSize, presentationTimeUs, 0);

        MediaCodec.BufferInfo outputInfo = new MediaCodec.BufferInfo();
        int outputIndex;
        while ((outputIndex = decoder.dequeueOutputBuffer(outputInfo, 0)) >= 0) {
            ByteBuffer output = decoder.getOutputBuffer(outputIndex);
            if (output != null && outputInfo.size > 0) {
                output.position(outputInfo.offset);
                output.limit(outputInfo.offset + outputInfo.size);
                while (output.hasRemaining()) {
                    int written = audioTrack.write(
                            output, output.remaining(), AudioTrack.WRITE_BLOCKING);
                    if (written <= 0) {
                        decoder.releaseOutputBuffer(outputIndex, false);
                        throw new IllegalStateException(
                                "Falha ao reproduzir áudio PCM.");
                    }
                }
            }
            decoder.releaseOutputBuffer(outputIndex, false);
        }
    }

    private void releasePlayback(MediaCodec decoder, AudioTrack audioTrack) {
        if (decoder != null) {
            decoder.release();
        }
        if (audioTrack != null) {
            audioTrack.release();
        }
    }

    private static final class Packet {
        final byte[] bytes;
        final int sessionId;
        final int sequenceNumber;
        final int payloadSize;

        Packet(byte[] bytes, int sessionId, int sequenceNumber, int payloadSize) {
            this.bytes = bytes;
            this.sessionId = sessionId;
            this.sequenceNumber = sequenceNumber;
            this.payloadSize = payloadSize;
        }
    }
}
