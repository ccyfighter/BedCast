package com.bedcast.app

import java.nio.ByteBuffer
import java.nio.ByteOrder

object Protocol {
    const val PORT = 38900

    const val PKT_DISCOVER_REQ: Byte = 0x01
    const val PKT_DISCOVER_RSP: Byte = 0x02
    const val PKT_START_STREAM: Byte = 0x03
    const val PKT_HEARTBEAT: Byte = 0x04
    const val PKT_STOP_STREAM: Byte = 0x05
    const val PKT_REQ_IDR: Byte = 0x06
    const val PKT_VIDEO_CHUNK: Byte = 0x10
    const val PKT_AUDIO_PACKET: Byte = 0x20

    const val VIDEO_HEADER_SIZE = 14
    const val AUDIO_HEADER_SIZE = 8

    fun buildStartPacket(width: Int, height: Int, fps: Int, bitrateKbps: Int): ByteArray {
        val buf = ByteBuffer.allocate(8).order(ByteOrder.BIG_ENDIAN)
        buf.put(PKT_START_STREAM)
        buf.putShort(width.toShort())
        buf.putShort(height.toShort())
        buf.put(fps.toByte())
        buf.putShort(bitrateKbps.toShort())
        return buf.array()
    }
}
