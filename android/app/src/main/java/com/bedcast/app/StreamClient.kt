package com.bedcast.app

import android.view.Surface
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.nio.ByteBuffer
import java.nio.ByteOrder

class StreamClient(
    private val onStatsUpdate: (fps: Int, kbps: Int) -> Unit
) {
    @Volatile
    private var running = false
    private var socket: DatagramSocket? = null
    private var targetAddress: InetAddress? = null
    private var rxThread: Thread? = null
    private var hbThread: Thread? = null

    private val videoDecoder = VideoDecoder()
    private val audioPlayer = AudioPlayer()

    private class FrameAssembler(val totalChunks: Int, val isKeyFrame: Boolean) {
        val chunks = arrayOfNulls<ByteArray>(totalChunks)
        var receivedCount = 0
        var totalBytes = 0
    }

    fun connect(ip: String, surface: Surface, width: Int, height: Int, fps: Int, bitrateKbps: Int) {
        disconnect()
        running = true

        videoDecoder.start(surface, width, height)
        audioPlayer.start()

        rxThread = Thread({
            try {
                val addr = InetAddress.getByName(ip)
                targetAddress = addr
                val sock = DatagramSocket()
                sock.receiveBufferSize = 512 * 1024
                sock.soTimeout = 500
                socket = sock

                val startPkt = Protocol.buildStartPacket(width, height, fps, bitrateKbps)
                repeat(3) {
                    sock.send(DatagramPacket(startPkt, startPkt.size, addr, Protocol.PORT))
                }

                startHeartbeatLoop(sock, addr)

                val rxBuf = ByteArray(2048)
                val packet = DatagramPacket(rxBuf, rxBuf.size)
                var currentFrameId = -1L
                var assembler: FrameAssembler? = null

                var framesInSec = 0
                var bytesInSec = 0L
                var lastStatTime = System.currentTimeMillis()

                while (running) {
                    try {
                        sock.receive(packet)
                    } catch (_: Exception) {
                        continue
                    }

                    val len = packet.length
                    if (len <= 0) continue
                    bytesInSec += len
                    val type = rxBuf[0]

                    if (type == Protocol.PKT_VIDEO_CHUNK && len >= Protocol.VIDEO_HEADER_SIZE) {
                        val bb = ByteBuffer.wrap(rxBuf, 1, Protocol.VIDEO_HEADER_SIZE - 1)
                            .order(ByteOrder.BIG_ENDIAN)
                        val frameId = bb.int.toLong() and 0xFFFFFFFFL
                        val chunkIdx = bb.short.toInt() and 0xFFFF
                        val totalChunks = bb.short.toInt() and 0xFFFF
                        val flags = bb.get().toInt()
                        val payloadLen = bb.short.toInt() and 0xFFFF

                        if (totalChunks <= 0 || chunkIdx >= totalChunks ||
                            Protocol.VIDEO_HEADER_SIZE + payloadLen > len) {
                            continue
                        }

                        if (frameId > currentFrameId) {
                            if (assembler != null && assembler.receivedCount < assembler.totalChunks) {
                                sendSingleByte(sock, addr, Protocol.PKT_REQ_IDR)
                            }
                            currentFrameId = frameId
                            assembler = FrameAssembler(totalChunks, (flags and 1) != 0)
                        }

                        val asm = assembler
                        if (frameId == currentFrameId && asm != null && asm.chunks[chunkIdx] == null) {
                            val chunkData = rxBuf.copyOfRange(
                                Protocol.VIDEO_HEADER_SIZE,
                                Protocol.VIDEO_HEADER_SIZE + payloadLen
                            )
                            asm.chunks[chunkIdx] = chunkData
                            asm.receivedCount++
                            asm.totalBytes += payloadLen

                            if (asm.receivedCount == asm.totalChunks) {
                                val fullFrame = ByteArray(asm.totalBytes)
                                var offset = 0
                                for (c in asm.chunks) {
                                    if (c != null) {
                                        System.arraycopy(c, 0, fullFrame, offset, c.size)
                                        offset += c.size
                                    }
                                }
                                videoDecoder.decodeFrame(fullFrame, asm.isKeyFrame)
                                framesInSec++
                                assembler = null
                            }
                        }
                    } else if (type == Protocol.PKT_AUDIO_PACKET && len >= Protocol.AUDIO_HEADER_SIZE) {
                        val bb = ByteBuffer.wrap(rxBuf, 5, 2).order(ByteOrder.BIG_ENDIAN)
                        val payloadLen = bb.short.toInt() and 0xFFFF
                        if (Protocol.AUDIO_HEADER_SIZE + payloadLen <= len) {
                            val pcm = rxBuf.copyOfRange(
                                Protocol.AUDIO_HEADER_SIZE,
                                Protocol.AUDIO_HEADER_SIZE + payloadLen
                            )
                            audioPlayer.enqueuePcm(pcm)
                        }
                    }

                    val now = System.currentTimeMillis()
                    if (now - lastStatTime >= 1000) {
                        val kbps = ((bytesInSec * 8) / 1000).toInt()
                        onStatsUpdate(framesInSec, kbps)
                        framesInSec = 0
                        bytesInSec = 0
                        lastStatTime = now
                    }
                }
            } catch (e: Exception) {
                e.printStackTrace()
            }
        }, "BedCast-RX").apply { start() }
    }

    private fun startHeartbeatLoop(sock: DatagramSocket, addr: InetAddress) {
        hbThread = Thread({
            while (running) {
                try {
                    sendSingleByte(sock, addr, Protocol.PKT_HEARTBEAT)
                    Thread.sleep(1000)
                } catch (_: Exception) {
                    break
                }
            }
        }, "BedCast-HB").apply { start() }
    }

    fun requestKeyFrame() {
        val sock = socket ?: return
        val addr = targetAddress ?: return
        Thread {
            try {
                sendSingleByte(sock, addr, Protocol.PKT_REQ_IDR)
            } catch (_: Exception) {
            }
        }.start()
    }

    private fun sendSingleByte(sock: DatagramSocket, addr: InetAddress, cmd: Byte) {
        val data = byteArrayOf(cmd)
        sock.send(DatagramPacket(data, 1, addr, Protocol.PORT))
    }

    fun disconnect() {
        running = false
        val sock = socket
        val addr = targetAddress
        if (sock != null && addr != null) {
            Thread {
                try {
                    repeat(3) {
                        sendSingleByte(sock, addr, Protocol.PKT_STOP_STREAM)
                    }
                    sock.close()
                } catch (_: Exception) {
                }
            }.start()
        }
        socket = null
        targetAddress = null

        hbThread?.interrupt()
        rxThread?.interrupt()
        hbThread = null
        rxThread = null

        videoDecoder.stop()
        audioPlayer.stop()
    }
}
