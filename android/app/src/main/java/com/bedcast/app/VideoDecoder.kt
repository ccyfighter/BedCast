package com.bedcast.app

import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Build
import android.view.Surface
import java.nio.ByteBuffer

class VideoDecoder {
    private var codec: MediaCodec? = null
    private var gotFirstKeyFrame = false
    private val bufferInfo = MediaCodec.BufferInfo()

    @Synchronized
    fun start(surface: Surface, width: Int, height: Int) {
        stop()
        gotFirstKeyFrame = false
        try {
            val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height)
            format.setInteger(
                MediaFormat.KEY_VIDEO_SCALING_MODE,
                MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT
            )
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            }
            val mc = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
            mc.configure(format, surface, null, 0)
            mc.start()
            codec = mc
        } catch (e: Exception) {
            e.printStackTrace()
            stop()
        }
    }

    @Synchronized
    fun decodeFrame(frameData: ByteArray, isKeyFrame: Boolean) {
        val mc = codec ?: return
        if (!gotFirstKeyFrame) {
            if (!isKeyFrame) return
            gotFirstKeyFrame = true
        }

        try {
            val inIdx = mc.dequeueInputBuffer(10_000)
            if (inIdx >= 0) {
                val inputBuf: ByteBuffer? = mc.getInputBuffer(inIdx)
                inputBuf?.clear()
                inputBuf?.put(frameData)
                val flags = if (isKeyFrame) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0
                mc.queueInputBuffer(inIdx, 0, frameData.size, System.nanoTime() / 1000L, flags)
            }

            while (true) {
                val outIdx = mc.dequeueOutputBuffer(bufferInfo, 0)
                if (outIdx >= 0) {
                    mc.releaseOutputBuffer(outIdx, true)
                } else {
                    break
                }
            }
        } catch (e: Exception) {
            e.printStackTrace()
        }
    }

    @Synchronized
    fun stop() {
        gotFirstKeyFrame = false
        try {
            codec?.stop()
            codec?.release()
        } catch (_: Exception) {
        }
        codec = null
    }
}
