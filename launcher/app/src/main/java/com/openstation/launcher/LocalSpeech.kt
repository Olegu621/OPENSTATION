package com.openstation.launcher

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaFormat
import android.media.MediaPlayer
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import android.util.Log
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.URL
import java.net.URLEncoder
import java.util.concurrent.CompletableFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import kotlin.concurrent.thread

/**
 * Main-thread owner for non-Live spoken replies (PC, Cloud, ChatGPT OAuth fallback, local alerts).
 * Plays instant bundled clips for short system confirmations; for free-form text replies uses
 * offline Android Russian TTS if installed, or natural Russian online TTS (sentence-chunked
 * prefetched MP3 playback via MediaPlayer) when the station has no TTS service installed.
 */
internal class LocalSpeech(private val context: Context) {
    private val handler = Handler(Looper.getMainLooper())
    private var engine: TextToSpeech? = null
    private var ready = false
    private var initializing = false
    private var ttsCheckedUnavailable = false
    @Volatile private var closed = false
    private var player: MediaPlayer? = null
    private var current = 0L
    private var phrase = ""
    private var isPc = false
    private var onlineStartedGen = -1L
    private val generation = AtomicLong(0L)
    private val trackLock = Object()
    private val synthMonitor = Object()
    private val synthResults = mutableMapOf<String, Boolean>()
    private var terminalTrackedGen = -1L
    private var trackedEpoch = 0L
    private var trackedActive = false
    private var activeTrack: AudioTrack? = null

    private data class TrackedPcm(val sampleRate: Int, val channels: Int, val pcm: ByteArray)
    private val tempFiles = mutableListOf<File>()
    private val timeout = Runnable { fallbackOrOnline(current) }

    private val assistantAudioAttrs: AudioAttributes = AudioAttributes.Builder()
        .setUsage(AudioAttributes.USAGE_ASSISTANT)
        .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
        .build()

    fun say(id: Long, text: String, pc: Boolean, tracked: Boolean = false, epoch: Long = 0) {
        if (closed || id <= 0) return
        stop()
        current = id
        phrase = text
        isPc = pc
        val gen = generation.incrementAndGet()
        if (tracked) {
            trackedActive = true
            trackedEpoch = epoch
            ensureEngineForTracked()
            thread(isDaemon = true, name = "LocalSpeechDrain-$id") {
                runTracked(id, gen, epoch, text, pc)
            }
            return
        }

        // Short local system confirmations play instantaneously from bundled raw clips.
        if (!pc) {
            val canned = matchCannedClip(text)
            if (canned != null) {
                if (canned == 0) return finish(id)
                return playRawClip(id, canned)
            }
        }

        if (ready) return speakOfflineTts(id)
        if (ttsCheckedUnavailable) return startOnlineTts(id, gen, text)
        handler.postDelayed(timeout, 1600)
        startEngineInit()
        if (!ready && !initializing && ttsCheckedUnavailable) startOnlineTts(id, gen, text)
    }

    private fun ensureEngineForTracked() {
        if (ready || ttsCheckedUnavailable || initializing) return
        handler.post {
            if (!closed && !ready && !ttsCheckedUnavailable && !initializing) startEngineInit()
        }
    }

    private fun startEngineInit() {
        if (ready || ttsCheckedUnavailable || initializing) return
        val service = android.content.Intent(TextToSpeech.Engine.INTENT_ACTION_TTS_SERVICE)
        if (context.packageManager.queryIntentServices(service, 0).isEmpty()) {
            ttsCheckedUnavailable = true
            return
        }
        initializing = true
        try {
            engine = TextToSpeech(context) { status ->
                handler.post {
                    initializing = false
                    if (closed) return@post
                    val tts = engine
                    ready = try {
                        val voice = tts?.voices?.firstOrNull {
                            it.locale.language == "ru" && !it.isNetworkConnectionRequired &&
                                !it.features.orEmpty().contains(TextToSpeech.Engine.KEY_FEATURE_NOT_INSTALLED)
                        }
                        status == TextToSpeech.SUCCESS && voice != null && tts.setVoice(voice) == TextToSpeech.SUCCESS
                    } catch (_: Exception) { false }
                    if (ready) {
                        tts?.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
                            override fun onStart(utteranceId: String?) {}
                            override fun onDone(utteranceId: String?) {
                                if (utteranceId?.startsWith("tr_") == true) {
                                    synchronized(synthMonitor) {
                                        synthResults[utteranceId] = true
                                        synthMonitor.notifyAll()
                                    }
                                } else handler.post { finish(utteranceId?.toLongOrNull() ?: 0) }
                            }
                            private fun reportError(utteranceId: String?) {
                                if (utteranceId?.startsWith("tr_") == true) {
                                    synchronized(synthMonitor) {
                                        synthResults[utteranceId] = false
                                        synthMonitor.notifyAll()
                                    }
                                } else handler.post { fallbackOrOnline(utteranceId?.toLongOrNull() ?: 0) }
                            }
                            @Deprecated("Deprecated in Java")
                            override fun onError(utteranceId: String?) = reportError(utteranceId)
                            override fun onError(utteranceId: String?, errorCode: Int) = reportError(utteranceId)
                        })
                    } else {
                        ttsCheckedUnavailable = true
                        engine?.shutdown()
                        engine = null
                    }
                    // Do not interrupt or duplicate if online TTS already started for this utterance
                    val curGen = generation.get()
                    if (!trackedActive && current != 0L && player == null && onlineStartedGen != curGen) {
                        if (ready) speakOfflineTts(current) else startOnlineTts(current, curGen, phrase)
                    }
                }
            }
        } catch (_: Exception) {
            initializing = false
            ttsCheckedUnavailable = true
        }
    }

    private fun speakOfflineTts(id: Long) {
        handler.removeCallbacks(timeout)
        // Advance generation so any superseded async TTS worker exits silently
        generation.incrementAndGet()
        if (engine?.speak(phrase, TextToSpeech.QUEUE_FLUSH, null, id.toString()) != TextToSpeech.SUCCESS) {
            startOnlineTts(id, generation.get(), phrase)
        }
    }

    private fun fallbackOrOnline(id: Long) {
        if (id == 0L || id != current || player != null || closed || trackedActive) return
        startOnlineTts(id, generation.get(), phrase)
    }

    private fun startOnlineTts(id: Long, gen: Long, rawText: String) {
        if (id == 0L || id != current || closed || generation.get() != gen) return
        if (onlineStartedGen == gen) return
        onlineStartedGen = gen
        handler.removeCallbacks(timeout)
        val chunks = splitTtsChunks(rawText)
        if (chunks.isEmpty()) return fallbackClip(id)

        val futures = Array(chunks.size) { CompletableFuture<File?>() }
        thread(isDaemon = true, name = "LocalSpeechTts-$id") {
            try {
                val firstFile = downloadTtsChunk(id, 0, chunks[0], gen)
                futures[0].complete(firstFile)
                if (firstFile == null) {
                    for (i in 1 until futures.size) futures[i].complete(null)
                    handler.post {
                        if (generation.get() == gen && current == id && !closed) {
                            fallbackClip(id)
                        }
                    }
                    return@thread
                }

                handler.post {
                    if (generation.get() != gen || current != id || closed) {
                        runCatching { firstFile.delete() }
                        return@post
                    }
                    playChunkIndex(id, gen, futures, 0)
                }

                // Sequentially prefetch remaining chunks; each slot resolves independently.
                for (i in 1 until chunks.size) {
                    if (generation.get() != gen || closed) break
                    val f = downloadTtsChunk(id, i, chunks[i], gen)
                    futures[i].complete(f)
                }
            } finally {
                for (fut in futures) {
                    if (!fut.isDone) fut.complete(null)
                }
            }
        }
    }

    private fun playChunkIndex(
        id: Long,
        gen: Long,
        futures: Array<CompletableFuture<File?>>,
        index: Int,
    ) {
        if (generation.get() != gen || current != id || closed) return
        if (index >= futures.size) return finish(id)

        val fut = futures[index]
        if (fut.isDone) {
            val file = runCatching { fut.getNow(null) }.getOrNull()
            if (file != null) playFileChunk(id, gen, futures, index, file)
            else if (index == 0) fallbackClip(id)
            else playChunkIndex(id, gen, futures, index + 1)
            return
        }

        thread(isDaemon = true, name = "LocalSpeechWait-$id") {
            val file = try {
                fut.get(10_500L, TimeUnit.MILLISECONDS)
            } catch (_: Exception) {
                null
            }
            handler.post {
                if (generation.get() != gen || current != id || closed) {
                    if (file != null) runCatching { file.delete() }
                    return@post
                }
                if (file != null) playFileChunk(id, gen, futures, index, file)
                else if (index == 0) fallbackClip(id)
                else playChunkIndex(id, gen, futures, index + 1)
            }
        }
    }

    private fun releaseCurrentPlayer() {
        val old = player
        player = null
        if (old != null) {
            runCatching { old.stop() }
            runCatching { old.release() }
        }
    }

    private fun playFileChunk(
        id: Long,
        gen: Long,
        futures: Array<CompletableFuture<File?>>,
        index: Int,
        file: File,
    ) {
        if (generation.get() != gen || current != id || closed) {
            runCatching { file.delete() }
            return
        }
        releaseCurrentPlayer()
        val mp = MediaPlayer()
        try {
            mp.setAudioAttributes(assistantAudioAttrs)
            mp.setDataSource(file.absolutePath)
            mp.setOnPreparedListener { readyMp ->
                if (player !== readyMp || generation.get() != gen || current != id || closed) {
                    if (player === readyMp) player = null
                    runCatching { readyMp.release() }
                    runCatching { file.delete() }
                    return@setOnPreparedListener
                }
                try {
                    readyMp.start()
                } catch (e: Exception) {
                    Log.w(TAG, "Online TTS start failed on chunk $index: ${e.message}")
                    if (player === readyMp) player = null
                    runCatching { readyMp.release() }
                    runCatching { file.delete() }
                    if (generation.get() == gen && current == id && !closed) {
                        if (index == 0) fallbackClip(id) else playChunkIndex(id, gen, futures, index + 1)
                    }
                }
            }
            mp.setOnCompletionListener {
                if (player === mp) player = null
                runCatching { mp.release() }
                runCatching { file.delete() }
                if (generation.get() == gen && current == id && !closed) {
                    playChunkIndex(id, gen, futures, index + 1)
                }
            }
            mp.setOnErrorListener { _, _, _ ->
                if (player === mp) player = null
                runCatching { mp.release() }
                runCatching { file.delete() }
                if (generation.get() == gen && current == id && !closed) {
                    if (index == 0) fallbackClip(id) else playChunkIndex(id, gen, futures, index + 1)
                }
                true
            }
            player = mp
            mp.prepareAsync()
        } catch (e: Exception) {
            Log.w(TAG, "Online TTS playback failed on chunk $index: ${e.message}")
            if (player === mp) player = null
            runCatching { mp.release() }
            runCatching { file.delete() }
            if (generation.get() == gen && current == id && !closed) {
                if (index == 0) fallbackClip(id) else playChunkIndex(id, gen, futures, index + 1)
            }
        }
    }

    private fun downloadTtsChunk(id: Long, index: Int, text: String, gen: Long): File? {
        if (generation.get() != gen || closed) return null
        val encoded = try { URLEncoder.encode(text, "UTF-8") } catch (_: Exception) { return null }
        val lang = if (containsCyrillic(text)) "ru" else "en"
        val urlStr = "https://translate.google.com/translate_tts?ie=UTF-8&client=tw-ob&tl=$lang&q=$encoded"
        var conn: HttpURLConnection? = null
        return try {
            conn = (URL(urlStr).openConnection() as HttpURLConnection).apply {
                requestMethod = "GET"
                connectTimeout = 4000
                readTimeout = 6000
                setRequestProperty("User-Agent", "Mozilla/5.0 (Linux; Android 9; OpenStationMax)")
                setRequestProperty("Accept", "audio/mpeg,*/*;q=0.8")
            }
            if (conn.responseCode != 200) {
                Log.w(TAG, "TTS HTTP ${conn.responseCode} for chunk $index")
                return null
            }
            val ctype = conn.contentType?.lowercase().orEmpty()
            if (ctype.isNotEmpty() && !ctype.contains("audio/") && !ctype.contains("octet-stream")) {
                Log.w(TAG, "TTS unexpected Content-Type '$ctype' on chunk $index")
                return null
            }
            val buf = ByteArrayOutputStream(16 * 1024)
            val tmp = ByteArray(8192)
            conn.inputStream.use { inp ->
                while (true) {
                    if (generation.get() != gen || closed) return null
                    val n = inp.read(tmp)
                    if (n <= 0) break
                    if (buf.size() + n > MAX_MP3_BYTES) {
                        Log.w(TAG, "TTS payload exceeded cap on chunk $index")
                        return null
                    }
                    buf.write(tmp, 0, n)
                }
            }
            val bytes = buf.toByteArray()
            if (bytes.size < 256 || generation.get() != gen || closed) return null
            val out = File(context.cacheDir, "os_tts_${id}_${gen}_${index}.mp3")
            out.writeBytes(bytes)
            val keep = synchronized(tempFiles) {
                if (generation.get() == gen && !closed) {
                    tempFiles.add(out)
                    true
                } else {
                    false
                }
            }
            if (!keep) {
                runCatching { out.delete() }
                return null
            }
            out
        } catch (e: Exception) {
            Log.w(TAG, "TTS fetch failed on chunk $index: ${e.message}")
            null
        } finally {
            conn?.disconnect()
        }
    }

    private fun matchCannedClip(text: String): Int? = when {
        text == "Добро пожаловать домой" -> R.raw.house_arrival
        text == "Спокойной ночи" -> R.raw.house_night
        text == "Режим кино включён" -> R.raw.house_cinema
        text == "Дверь открыта" -> R.raw.house_door
        text == "Обнаружено движение" -> R.raw.house_motion
        text == "В комнате жарко" -> R.raw.house_hot
        text == "В комнате прохладно" -> R.raw.house_cold
        text == "Высокая влажность" -> R.raw.house_humidity
        text == "Высокая потребляемая мощность" -> R.raw.house_power
        text.startsWith("Таймер на ") -> R.raw.os_timer
        text.startsWith("Последний таймер") -> R.raw.os_cancel
        text == "Нет таймеров" -> R.raw.os_empty
        text == "Запомнила" || text == "Уже запомнила" -> R.raw.os_note
        text.startsWith("Не расслышала") -> R.raw.os_unknown
        text.startsWith("Локально доступны") || text.startsWith("Эта команда") -> R.raw.os_local
        text.startsWith("Громкость") || text.startsWith("Сигнал выключен") ||
            text.startsWith("Команда Zigbee") -> R.raw.os_done
        text.startsWith("Ищу в папке") -> 0
        else -> null
    }

    private fun fallbackClip(id: Long) {
        if (id == 0L || id != current || player != null || closed) return
        handler.removeCallbacks(timeout)
        val clip = matchCannedClip(phrase) ?: when {
            phrase.startsWith("Не удалось") || phrase.contains("недоступна") ||
                phrase.startsWith("Укажите") || phrase.contains("не готово") ||
                phrase.startsWith("Выполните вход") -> R.raw.os_error
            isPc -> R.raw.os_pc
            else -> R.raw.os_pc
        }
        if (clip == 0) return finish(id)
        playRawClip(id, clip)
    }

    private fun playRawClip(id: Long, clip: Int) {
        val gen = generation.get()
        releaseCurrentPlayer()
        val afd = try {
            context.resources.openRawResourceFd(clip)
        } catch (_: Exception) {
            return finish(id)
        } ?: return finish(id)
        val mp = MediaPlayer()
        try {
            mp.setAudioAttributes(assistantAudioAttrs)
            mp.setDataSource(afd.fileDescriptor, afd.startOffset, afd.length)
            runCatching { afd.close() }
            mp.setOnPreparedListener { readyMp ->
                if (player !== readyMp || generation.get() != gen || current != id || closed) {
                    if (player === readyMp) player = null
                    runCatching { readyMp.release() }
                    return@setOnPreparedListener
                }
                try {
                    readyMp.start()
                } catch (_: Exception) {
                    finish(id)
                }
            }
            mp.setOnCompletionListener { finish(id) }
            mp.setOnErrorListener { _, _, _ -> finish(id); true }
            player = mp
            mp.prepareAsync()
        } catch (_: Exception) {
            runCatching { afd.close() }
            if (player === mp) player = null
            runCatching { mp.release() }
            finish(id)
        }
    }

    private fun isTrackedAlive(id: Long, gen: Long): Boolean =
        !closed && generation.get() == gen && current == id && trackedActive

    private fun sendUdpDone(payload: String) {
        thread(isDaemon = true, name = "LocalSpeechDone") {
            try {
                val data = payload.toByteArray(Charsets.UTF_8)
                DatagramSocket().use {
                    it.send(DatagramPacket(data, data.size, InetAddress.getByName("127.0.0.1"), 8087))
                }
            } catch (_: Exception) {}
        }
    }

    private fun reportTrackedTerminal(gen: Long, id: Long, epoch: Long, outcome: String) {
        synchronized(trackLock) {
            if (terminalTrackedGen == gen) return
            terminalTrackedGen = gen
        }
        sendUdpDone("{\"cmd\":\"local_speech_done\",\"id\":$id,\"epoch\":$epoch,\"outcome\":\"$outcome\"}")
    }

    private fun releaseActiveTrack() {
        val t: AudioTrack = synchronized(trackLock) {
            val cur = activeTrack
            activeTrack = null
            cur
        } ?: return
        runCatching { t.pause() }
        runCatching { t.flush() }
        runCatching { t.stop() }
        runCatching { t.release() }
    }

    private fun synthesizeWavBlocking(tts: TextToSpeech, text: String, id: Long, gen: Long): File? {
        val file = File(context.cacheDir, "os_tts_tr_${id}_${gen}.wav")
        runCatching { file.delete() }
        val key = "tr_${id}_${gen}"
        val rc = try {
            tts.synthesizeToFile(text, Bundle(), file, key)
        } catch (_: Exception) {
            TextToSpeech.ERROR
        }
        if (rc != TextToSpeech.SUCCESS) return null
        val deadline = SystemClock.elapsedRealtime() + 10_000L
        synchronized(synthMonitor) {
            while (!synthResults.containsKey(key)) {
                val rem = deadline - SystemClock.elapsedRealtime()
                if (rem <= 0) break
                try { synthMonitor.wait(minOf(rem, 200L)) } catch (_: InterruptedException) { break }
            }
        }
        val ok = synchronized(synthMonitor) { synthResults.remove(key) == true }
        if (!ok || !isSynthFileValid(file)) {
            runCatching { file.delete() }
            return null
        }
        return file
    }

    private fun isSynthFileValid(f: File): Boolean = f.exists() && f.length() in 45L..(64L * 1024 * 1024)

    private fun decodeMp3ToPcm(file: File): TrackedPcm? {
        val extractor = MediaExtractor()
        return try {
            extractor.setDataSource(file.absolutePath)
            decodeExtractorPcm(extractor)
        } catch (_: Exception) {
            null
        } finally {
            runCatching { extractor.release() }
        }
    }

    private fun decodeExtractorPcm(extractor: MediaExtractor): TrackedPcm? {
        var trackIdx = -1
        for (i in 0 until extractor.trackCount) {
            val mime = extractor.getTrackFormat(i).getString(MediaFormat.KEY_MIME).orEmpty()
            if (mime.startsWith("audio/")) { trackIdx = i; break }
        }
        if (trackIdx < 0) return null
        extractor.selectTrack(trackIdx)
        val srcFormat = extractor.getTrackFormat(trackIdx)
        val mime = srcFormat.getString(MediaFormat.KEY_MIME) ?: return null
        var codec: MediaCodec? = null
        try {
            val c = MediaCodec.createDecoderByType(mime)
            codec = c
            c.configure(srcFormat, null, null, 0)
            c.start()
            var sampleRate = srcFormat.getInteger(MediaFormat.KEY_SAMPLE_RATE)
            var channels = srcFormat.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
            val out = ByteArrayOutputStream(256 * 1024)
            val info = MediaCodec.BufferInfo()
            var inputDone = false
            val deadline = SystemClock.elapsedRealtime() + 20_000L
            while (SystemClock.elapsedRealtime() < deadline && out.size() <= MAX_TRACKED_PCM_BYTES) {
                if (!inputDone) {
                    val inIdx = c.dequeueInputBuffer(10_000L)
                    if (inIdx >= 0) {
                        val buf = c.getInputBuffer(inIdx) ?: return null
                        val n = extractor.readSampleData(buf, 0)
                        if (n < 0) {
                            c.queueInputBuffer(inIdx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                            inputDone = true
                        } else {
                            c.queueInputBuffer(inIdx, 0, n, extractor.sampleTime, 0)
                            extractor.advance()
                        }
                    }
                }
                val outIdx = c.dequeueOutputBuffer(info, 10_000L)
                if (outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    val nf = c.outputFormat
                    sampleRate = nf.getInteger(MediaFormat.KEY_SAMPLE_RATE)
                    channels = nf.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
                } else if (outIdx >= 0) {
                    val ob = c.getOutputBuffer(outIdx)
                    if (ob != null && info.size > 0) {
                        val bytes = ByteArray(info.size)
                        ob.position(info.offset)
                        ob.limit(info.offset + info.size)
                        ob.get(bytes)
                        out.write(bytes, 0, bytes.size)
                    }
                    c.releaseOutputBuffer(outIdx, false)
                    if ((info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break
                }
            }
            val pcm = out.toByteArray()
            if (pcm.size < 4 || sampleRate <= 0 || channels <= 0) return null
            return TrackedPcm(sampleRate, channels, pcm)
        } catch (_: Exception) {
            return null
        } finally {
            codec?.let {
                runCatching { it.stop() }
                runCatching { it.release() }
            }
        }
    }

    // Streams PCM blocks into one AudioTrack, then waits for playback head >= written frames.
    private fun runTracked(id: Long, gen: Long, epoch: Long, text: String, pc: Boolean) {
        var track: AudioTrack? = null
        var trackRate = 0
        var trackChannels = 0
        var writtenBytes = 0L
        try {
            fun writeBlock(data: TrackedPcm): Boolean {
                if (!isTrackedAlive(id, gen)) return false
                val frameBytes = data.channels * 2
                if (frameBytes <= 0 || data.pcm.isEmpty()) return false
                if (track == null) {
                    val mask = if (data.channels == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO
                    val minBuf = AudioTrack.getMinBufferSize(data.sampleRate, mask, AudioFormat.ENCODING_PCM_16BIT)
                    val t = AudioTrack.Builder()
                        .setAudioAttributes(assistantAudioAttrs)
                        .setAudioFormat(
                            AudioFormat.Builder().setSampleRate(data.sampleRate)
                                .setEncoding(AudioFormat.ENCODING_PCM_16BIT).setChannelMask(mask).build()
                        )
                        .setTransferMode(AudioTrack.MODE_STREAM)
                        .setBufferSizeInBytes(maxOf(minBuf * 2, 65_536))
                        .build()
                    if (t.state != AudioTrack.STATE_INITIALIZED) {
                        runCatching { t.release() }
                        return false
                    }
                    synchronized(trackLock) {
                        if (!isTrackedAlive(id, gen)) { runCatching { t.release() }; return false }
                        activeTrack = t
                    }
                    track = t
                    trackRate = data.sampleRate
                    trackChannels = data.channels
                    t.play()
                }
                if (data.sampleRate != trackRate || data.channels != trackChannels) return false
                var off = 0
                val buf = data.pcm
                while (off < buf.size) {
                    if (!isTrackedAlive(id, gen)) return false
                    val size = minOf(4096, buf.size - off)
                    val n: Int = synchronized(trackLock) {
                        if (!isTrackedAlive(id, gen)) return false
                        runCatching { track!!.write(buf, off, size, AudioTrack.WRITE_NON_BLOCKING) }.getOrDefault(-1)
                    }
                    when {
                        n < 0 -> return false
                        n == 0 -> Thread.sleep(5L)
                        else -> {
                            off += n
                            writtenBytes += n
                        }
                    }
                }
                return true
            }

            var cannedData: TrackedPcm? = null
            if (!pc) {
                val clip = matchCannedClip(text)
                if (clip != null && clip != 0) {
                    cannedData = try {
                        context.resources.openRawResource(clip).use { inp ->
                            parseWavPcm(inp.readBytes())?.let { TrackedPcm(it.sampleRate, it.channels, it.pcm) }
                        }
                    } catch (_: Exception) { null }
                }
            }
            if (cannedData != null) {
                if (!writeBlock(cannedData)) {
                    if (isTrackedAlive(id, gen)) reportTrackedTerminal(gen, id, epoch, "failed")
                    return
                }
            } else {
                // Give Android TTS service up to 1.5 s to become ready for synthesis-to-file.
                val readyDeadline = SystemClock.elapsedRealtime() + 1_500L
                while (!ready && !ttsCheckedUnavailable && SystemClock.elapsedRealtime() < readyDeadline) {
                    if (!isTrackedAlive(id, gen)) return
                    Thread.sleep(40L)
                }
                var offlinePcm: TrackedPcm? = null
                if (ready) {
                    val tts = engine
                    val wav = if (tts != null) synthesizeWavBlocking(tts, text, id, gen) else null
                    if (wav != null) {
                        offlinePcm = try {
                            if (isSynthFileValid(wav)) {
                                parseWavPcm(wav.readBytes())?.let { TrackedPcm(it.sampleRate, it.channels, it.pcm) }
                            } else null
                        } catch (_: Exception) { null } finally {
                            runCatching { wav.delete() }
                        }
                    }
                }
                if (offlinePcm != null) {
                    if (!writeBlock(offlinePcm)) {
                        if (isTrackedAlive(id, gen)) reportTrackedTerminal(gen, id, epoch, "failed")
                        return
                    }
                } else {
                    val chunks = splitTtsChunks(text)
                    if (chunks.isEmpty()) {
                        reportTrackedTerminal(gen, id, epoch, "missing")
                        return
                    }
                    for (i in chunks.indices) {
                        if (!isTrackedAlive(id, gen)) return
                        val f = downloadTtsChunk(id, i, chunks[i], gen)
                        if (f == null) {
                            if (isTrackedAlive(id, gen)) reportTrackedTerminal(gen, id, epoch, "missing")
                            return
                        }
                        val decoded = try { decodeMp3ToPcm(f) } finally { runCatching { f.delete() } }
                        if (decoded == null || !writeBlock(decoded)) {
                            if (isTrackedAlive(id, gen)) reportTrackedTerminal(gen, id, epoch, "failed")
                            return
                        }
                    }
                }
            }

            val totalFrames = writtenBytes / (trackChannels.coerceAtLeast(1) * 2)
            if (track == null || totalFrames <= 0L) {
                reportTrackedTerminal(gen, id, epoch, "missing")
                return
            }
            val durationMs = (totalFrames * 1000L) / trackRate.coerceAtLeast(1)
            val deadline = SystemClock.elapsedRealtime() + minOf(45_000L, durationMs + 12_000L).coerceAtLeast(2_000L)
            var lastReportedHead = -1L
            var lastProgressSentMs = 0L
            while (isTrackedAlive(id, gen)) {
                val t = synchronized(trackLock) { if (isTrackedAlive(id, gen)) track else null } ?: return
                val head = t.playbackHeadPosition.toLong() and 0xffffffffL
                if (playbackHeadReached(head, totalFrames)) {
                    releaseActiveTrack()
                    reportTrackedTerminal(gen, id, epoch, "drained")
                    return
                }
                val nowMs = SystemClock.elapsedRealtime()
                if (nowMs >= deadline) {
                    releaseActiveTrack()
                    reportTrackedTerminal(gen, id, epoch, "failed")
                    return
                }
                if (head > lastReportedHead && nowMs - lastProgressSentMs >= 1000L) {
                    lastReportedHead = head
                    lastProgressSentMs = nowMs
                    sendUdpDone("{\"cmd\":\"local_speech_progress\",\"id\":$id,\"epoch\":$epoch,\"head\":$head}")
                }
                Thread.sleep(15L)
            }
        } catch (_: Exception) {
            if (isTrackedAlive(id, gen)) reportTrackedTerminal(gen, id, epoch, "failed")
        } finally {
            if (!isTrackedAlive(id, gen)) releaseActiveTrack()
        }
    }

    private fun cleanupTempFiles() {
        val snap: List<File>
        synchronized(tempFiles) {
            snap = tempFiles.toList()
            tempFiles.clear()
        }
        for (f in snap) {
            runCatching { if (f.exists()) f.delete() }
        }
    }

    private fun finish(id: Long) {
        if (id <= 0 || current != id || trackedActive) return
        current = 0L
        phrase = ""
        generation.incrementAndGet()
        handler.removeCallbacks(timeout)
        runCatching { engine?.stop() }
        releaseCurrentPlayer()
        cleanupTempFiles()
        sendUdpDone("{\"cmd\":\"local_speech_done\",\"id\":$id}")
    }

    fun stop() {
        releaseActiveTrack()
        val wasTracked = trackedActive
        val oldId = current
        val oldEpoch = trackedEpoch
        val oldGen = generation.get()
        trackedActive = false
        generation.incrementAndGet()
        if (wasTracked) {
            current = 0L
            phrase = ""
            handler.removeCallbacks(timeout)
            runCatching { engine?.stop() }
            cleanupTempFiles()
            reportTrackedTerminal(oldGen, oldId, oldEpoch, "cancelled")
            return
        }
        if (current == 0L) {
            cleanupTempFiles()
            return
        }
        runCatching { engine?.stop() }
        finish(current)
    }

    fun close() {
        closed = true
        handler.removeCallbacksAndMessages(null)
        stop()
        engine?.shutdown()
        engine = null
    }

    companion object {
        private const val TAG = "LocalSpeech"
        private const val MAX_CHUNKS = 12
        private const val MAX_MP3_BYTES = 512 * 1024
        private const val MAX_TRACKED_PCM_BYTES = 32 * 1024 * 1024
        private const val MAX_WAV_BYTES = 64 * 1024 * 1024

        internal data class WavPcm(val sampleRate: Int, val channels: Int, val pcm: ByteArray)

        internal fun playbackHeadReached(head: Long, writtenFrames: Long): Boolean =
            writtenFrames > 0L && head >= writtenFrames

        private fun u16le(b: ByteArray, off: Int): Int =
            (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8)

        private fun u32le(b: ByteArray, off: Int): Long =
            (b[off].toLong() and 0xFFL) or ((b[off + 1].toLong() and 0xFFL) shl 8) or
                ((b[off + 2].toLong() and 0xFFL) shl 16) or ((b[off + 3].toLong() and 0xFFL) shl 24)

        // Parse RIFF/WAVE PCM16 (mono/stereo), tolerating fmt extensions and odd-sized chunks.
        internal fun parseWavPcm(bytes: ByteArray): WavPcm? {
            if (bytes.size < 44 || bytes.size > MAX_WAV_BYTES) return null
            fun tag(off: Int, s: String) = (0 until 4).all { bytes[off + it] == s[it].code.toByte() }
            if (!tag(0, "RIFF") || !tag(8, "WAVE")) return null
            var pos = 12
            var channels = 0
            var sampleRate = 0
            var pcm: ByteArray? = null
            while (pos + 8 <= bytes.size) {
                val size = u32le(bytes, pos + 4)
                if (size > Int.MAX_VALUE || size < 0) return null
                val dataStart = pos + 8
                val end = dataStart.toLong() + size
                if (end > bytes.size.toLong()) return null
                when {
                    tag(pos, "fmt ") -> {
                        if (size < 16) return null
                        val audioFormat = u16le(bytes, dataStart)
                        channels = u16le(bytes, dataStart + 2)
                        sampleRate = u32le(bytes, dataStart + 4).toInt()
                        val bits = u16le(bytes, dataStart + 14)
                        if (audioFormat != 1 || bits != 16 || (channels != 1 && channels != 2) || sampleRate !in 8000..192000)
                            return null
                    }
                    tag(pos, "data") -> {
                        if (size == 0L || size % (channels.coerceAtLeast(1) * 2) != 0L || channels == 0) return null
                        val out = ByteArray(size.toInt())
                        System.arraycopy(bytes, dataStart, out, 0, out.size)
                        pcm = out
                    }
                }
                pos = (dataStart + size.toInt() + 1) and 1.inv()
            }
            val p = pcm ?: return null
            if (channels == 0 || sampleRate == 0 || p.isEmpty()) return null
            return WavPcm(sampleRate, channels, p)
        }
        private val MD_LINK_RE = Regex("\\[([^\\]]+)]\\([^)]+\\)")
        private val MD_NOISE_RE = Regex("[*_`~#]+")
        private val SPACE_RE = Regex("\\s+")

        internal fun containsCyrillic(text: String): Boolean =
            text.any { it in '\u0400'..'\u04FF' }

        internal fun cleanSpokenText(raw: String): String {
            var s = MD_LINK_RE.replace(raw, "$1")
            s = MD_NOISE_RE.replace(s, "")
            s = s.replace("\r\n", ". ").replace('\n', ' ')
            return SPACE_RE.replace(s, " ").trim()
        }

        internal fun splitTtsChunks(raw: String, maxLen: Int = 180): List<String> {
            val clean = cleanSpokenText(raw)
            if (clean.isEmpty()) return emptyList()
            val limit = maxLen.coerceIn(40, 200)
            val out = mutableListOf<String>()
            var pos = 0
            while (pos < clean.length && out.size < MAX_CHUNKS) {
                while (pos < clean.length && clean[pos] == ' ') pos++
                if (pos >= clean.length) break
                val rem = clean.length - pos
                if (rem <= limit) {
                    val tail = clean.substring(pos).trim()
                    if (tail.isNotEmpty()) out.add(tail)
                    break
                }
                val end = pos + limit
                var cut = -1
                for (i in end downTo pos + limit / 3) {
                    val ch = clean[i - 1]
                    if ((ch == '.' || ch == '!' || ch == '?') && (i >= clean.length || clean[i] == ' ')) {
                        cut = i
                        break
                    }
                }
                if (cut < 0) {
                    for (i in end downTo pos + limit / 2) {
                        val ch = clean[i - 1]
                        if ((ch == ',' || ch == ';' || ch == ':' || ch == '—') && (i >= clean.length || clean[i] == ' ')) {
                            cut = i
                            break
                        }
                    }
                }
                if (cut < 0) {
                    val sp = clean.lastIndexOf(' ', end)
                    if (sp > pos) cut = sp
                }
                if (cut <= pos) cut = end
                val piece = clean.substring(pos, cut).trim()
                if (piece.isNotEmpty()) out.add(piece)
                pos = cut
            }
            return out
        }
    }
}
