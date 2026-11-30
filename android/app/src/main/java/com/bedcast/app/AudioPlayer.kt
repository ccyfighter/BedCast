package com.bedcast.app

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

class AudioPlayer {
    @Volatile
    private var running = false
    private var thread: Thread? = null
    private val queue = LinkedBlockingQueue<ByteArray>(30)

    fun start() {
        stop()
        queue.clear()
        running = true
        thread = Thread({
            val sampleRate = 48000
            val channelConfig = AudioFormat.CHANNEL_OUT_STEREO
            val encoding = AudioFormat.ENCODING_PCM_16BIT
            val minBuf = AudioTrack.getMinBufferSize(sampleRate, channelConfig, encoding)

            val track = AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                        .build()
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setSampleRate(sampleRate)
                        .setChannelMask(channelConfig)
                        .setEncoding(encoding)
                        .build()
                )
                .setBufferSizeInBytes(minBuf * 2)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
                .build()

            try {
                track.play()
                while (running) {
                    val pcm = queue.poll(50, TimeUnit.MILLISECONDS) ?: continue
                    track.write(pcm, 0, pcm.size)
                }
            } catch (_: Exception) {
            } finally {
                try {
                    track.stop()
                    track.release()
                } catch (_: Exception) {
                }
            }
        }, "BedCast-Audio").apply { start() }
    }

    fun enqueuePcm(data: ByteArray) {
        if (!running) return
        if (queue.remainingCapacity() == 0) {
            queue.poll()
        }
        queue.offer(data)
    }

    fun stop() {
        running = false
        thread?.interrupt()
        thread = null
        queue.clear()
    }
}
