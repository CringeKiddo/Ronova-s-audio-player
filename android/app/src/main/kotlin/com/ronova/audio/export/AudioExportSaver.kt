package com.ronova.audio.export

import android.content.ContentValues
import android.content.Context
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaMuxer
import android.media.MediaScannerConnection
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile

/**
 * Finishes an export: the native engine renders the edited song to a temporary WAV / MP3 in the
 * cache folder; this class turns the WAV into Opus when asked and copies the result into the
 * public Downloads folder (MediaStore on Android 10+, a plain file copy on older versions).
 */
object AudioExportSaver {

    class ExportFailure(message: String) : Exception(message)

    data class Saved(val displayName: String, val location: String)

    /** [format]: "wav", "mp3" or "opus". [baseName] has no extension. Blocking: call off the main thread. */
    fun save(context: Context, tempPath: String, format: String, baseName: String): Saved {
        val temp = File(tempPath)
        val staged = ArrayList<File>()
        try {
            if (!temp.exists() || temp.length() < 64) throw ExportFailure("The rendered file is missing.")
            val safeBase = sanitize(baseName)
            val (source, extension, mime) = when (format) {
                "opus" -> {
                    val opus = File(context.cacheDir, "ronova_export_${System.nanoTime()}.opus")
                    staged.add(opus)
                    encodeOpus(temp, opus)
                    Triple(opus, "opus", "audio/ogg")
                }
                "mp3" -> Triple(temp, "mp3", "audio/mpeg")
                else -> Triple(temp, "wav", "audio/wav")
            }
            return copyToDownloads(context, source, "$safeBase.$extension", mime)
        } finally {
            for (file in staged) file.delete()
            temp.delete()
        }
    }

    private fun sanitize(name: String): String {
        val cleaned = name
            .replace(Regex("[\\\\/:*?\"<>|\\p{Cntrl}]"), " ")
            .replace(Regex("\\s+"), " ")
            .trim()
            .trim('.')
        val limited = if (cleaned.length > 120) cleaned.substring(0, 120).trim() else cleaned
        return if (limited.isEmpty()) "Ronova export" else limited
    }

    // ---- Downloads -------------------------------------------------------------------------------

    private fun copyToDownloads(context: Context, source: File, displayName: String, mime: String): Saved {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val resolver = context.contentResolver
            val values = ContentValues().apply {
                put(MediaStore.MediaColumns.DISPLAY_NAME, displayName)
                put(MediaStore.MediaColumns.MIME_TYPE, mime)
                put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS)
                put(MediaStore.MediaColumns.IS_PENDING, 1)
            }
            val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
                ?: throw ExportFailure("Could not create a file in Downloads.")
            try {
                val output = resolver.openOutputStream(uri) ?: throw IOException("Downloads is not writable")
                output.use { out -> source.inputStream().use { input -> input.copyTo(out, 256 * 1024) } }
                val done = ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }
                resolver.update(uri, done, null, null)
            } catch (e: Exception) {
                resolver.delete(uri, null, null)
                throw ExportFailure(e.message ?: "Saving to Downloads failed.")
            }
            var finalName = displayName
            try {
                resolver.query(uri, arrayOf(MediaStore.MediaColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                    if (cursor.moveToFirst()) finalName = cursor.getString(0) ?: displayName
                }
            } catch (_: Exception) {
                // The name is only used for the confirmation message.
            }
            return Saved(finalName, "Downloads")
        }

        @Suppress("DEPRECATION")
        val downloads = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)
        if (!downloads.exists() && !downloads.mkdirs()) throw ExportFailure("Could not open the Downloads folder.")
        var target = File(downloads, displayName)
        val dot = displayName.lastIndexOf('.')
        val stem = if (dot > 0) displayName.substring(0, dot) else displayName
        val ext = if (dot > 0) displayName.substring(dot) else ""
        var counter = 1
        while (target.exists()) {
            target = File(downloads, "$stem ($counter)$ext")
            counter++
        }
        try {
            source.copyTo(target)
        } catch (e: Exception) {
            throw ExportFailure("Saving to Downloads failed. Allow storage access for Ronova and try again.")
        }
        MediaScannerConnection.scanFile(context, arrayOf(target.absolutePath), arrayOf(mime), null)
        return Saved(target.name, "Downloads")
    }

    // ---- Opus ----------------------------------------------------------------------------------------

    private const val WAV_HEADER_BYTES = 44L
    private const val OPUS_BITRATE = 320_000
    private const val TIMEOUT_US = 10_000L

    /** Encodes the 16-bit stereo WAV written by the native exporter into an Ogg-Opus file. */
    private fun encodeOpus(wav: File, target: File) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            throw ExportFailure("Opus export needs Android 10 or newer. Use WAV or MP3 on this phone.")
        }
        val input = RandomAccessFile(wav, "r")
        input.use { source ->
            val header = ByteArray(44)
            source.readFully(header)
            val sampleRate = (header[24].toInt() and 0xFF) or
                ((header[25].toInt() and 0xFF) shl 8) or
                ((header[26].toInt() and 0xFF) shl 16) or
                ((header[27].toInt() and 0xFF) shl 24)
            val format = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_OPUS, sampleRate, 2).apply {
                setInteger(MediaFormat.KEY_BIT_RATE, OPUS_BITRATE)
                setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16 * 1024)
            }
            val codec = try {
                MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_OPUS)
            } catch (e: Exception) {
                throw ExportFailure("This phone has no Opus encoder. Use WAV or MP3 instead.")
            }
            var muxer: MediaMuxer? = null
            var muxerStarted = false
            try {
                codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                codec.start()
                val activeMuxer = MediaMuxer(target.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_OGG)
                muxer = activeMuxer
                var trackIndex = -1
                val info = MediaCodec.BufferInfo()
                val scratch = ByteArray(16 * 1024)
                var framesQueued = 0L
                var inputDone = false
                var outputDone = false
                val totalBytes = source.length() - WAV_HEADER_BYTES

                while (!outputDone) {
                    if (!inputDone) {
                        val index = codec.dequeueInputBuffer(TIMEOUT_US)
                        if (index >= 0) {
                            val buffer = codec.getInputBuffer(index)
                                ?: throw ExportFailure("The Opus encoder gave no input buffer.")
                            buffer.clear()
                            val remaining = totalBytes - framesQueued * 4
                            val want = minOf(buffer.remaining().toLong(), scratch.size.toLong(), remaining).toInt() and 3.inv()
                            if (want <= 0) {
                                codec.queueInputBuffer(index, 0, 0, framesQueued * 1_000_000L / sampleRate, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                                inputDone = true
                            } else {
                                source.readFully(scratch, 0, want)
                                buffer.put(scratch, 0, want)
                                val ptsUs = framesQueued * 1_000_000L / sampleRate
                                codec.queueInputBuffer(index, 0, want, ptsUs, 0)
                                framesQueued += want / 4
                            }
                        }
                    }
                    var drained = false
                    while (!drained && !outputDone) {
                        val out = codec.dequeueOutputBuffer(info, if (inputDone) TIMEOUT_US else 0L)
                        when {
                            out == MediaCodec.INFO_TRY_AGAIN_LATER -> drained = true
                            out == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                                trackIndex = activeMuxer.addTrack(codec.outputFormat)
                                activeMuxer.start()
                                muxerStarted = true
                            }
                            out >= 0 -> {
                                val data = codec.getOutputBuffer(out)
                                val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0
                                if (data != null && info.size > 0 && !isConfig && muxerStarted) {
                                    data.position(info.offset)
                                    data.limit(info.offset + info.size)
                                    activeMuxer.writeSampleData(trackIndex, data, info)
                                }
                                codec.releaseOutputBuffer(out, false)
                                if ((info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) outputDone = true
                            }
                        }
                    }
                }
            } catch (e: ExportFailure) {
                throw e
            } catch (e: Exception) {
                throw ExportFailure("Opus encoding failed: ${e.message ?: "unknown error"}")
            } finally {
                try { codec.stop() } catch (_: Exception) {}
                codec.release()
                try { if (muxerStarted) muxer?.stop() } catch (_: Exception) {}
                try { muxer?.release() } catch (_: Exception) {}
            }
        }
        if (!target.exists() || target.length() < 64) throw ExportFailure("The Opus file came out empty.")
    }
}
