#include "ronova_offline_exporter.h"

#include <android/log.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "brickwall_limiter_dsp.h"
#include "native_audio_decoder.h"
#include "parametric_eq_dsp.h"
#include "ronova_dsp_bridge.h"
#include "ronova_mode_dsp.h"
#include "ronova_mp3_encoder.h"
#include "speed_reverb_dsp.h"

namespace ronova {

namespace {

constexpr const char* kTag = "RonovaExport";
#define XLOGI(...) __android_log_print(ANDROID_LOG_INFO, kTag, __VA_ARGS__)
#define XLOGE(...) __android_log_print(ANDROID_LOG_ERROR, kTag, __VA_ARGS__)

constexpr int kBlock = 512;
constexpr int kDecodeChunk = 2048;
constexpr int kTempoOut = 8192;
constexpr int kMaxDecoderStalls = 150;  // ~30 s without a single decoded frame
constexpr std::uint64_t kMaxWavBytes = 0xFFFFFF00ull;
constexpr int kMp3BitrateKbps = 320;

// ---- Tiny TPDF dither (only used when dropping to 16 bits) ---------------------------------------
struct Dither {
  std::uint32_t state = 0x9E3779B9u;
  float next() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);  // 0..1
  }
  float tpdf() { return next() - next(); }  // -1 .. 1 (in LSBs)
};

inline std::int16_t toPcm16(float v, Dither& dither) {
  float scaled = v * 32767.0f + dither.tpdf();
  scaled = std::min(32767.0f, std::max(-32768.0f, scaled));
  return static_cast<std::int16_t>(std::lrintf(scaled));
}

// ---- WAV writer -------------------------------------------------------------------------------
class WavWriter {
 public:
  ~WavWriter() {
    if (file_) std::fclose(file_);
  }

  bool open(const std::string& path, int sampleRate, int bits) {
    file_ = std::fopen(path.c_str(), "wb");
    if (!file_) return false;
    rate_ = sampleRate;
    bits_ = bits;
    std::uint8_t header[44] = {};
    return std::fwrite(header, 1, sizeof(header), file_) == sizeof(header);  // patched in finish()
  }

  bool write(const float* interleaved, int frames) {
    if (!file_ || frames <= 0) return file_ != nullptr;
    const size_t samples = static_cast<size_t>(frames) * 2;
    if (bits_ == 16) {
      buffer_.resize(samples * 2);
      for (size_t i = 0; i < samples; ++i) {
        const std::int16_t v = toPcm16(interleaved[i], dither_);
        buffer_[2 * i] = static_cast<std::uint8_t>(v & 0xFF);
        buffer_[2 * i + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
      }
    } else {
      buffer_.resize(samples * 3);
      for (size_t i = 0; i < samples; ++i) {
        float x = std::min(1.0f, std::max(-1.0f, interleaved[i]));
        const std::int32_t v = static_cast<std::int32_t>(std::lrintf(x * 8388607.0f));
        buffer_[3 * i] = static_cast<std::uint8_t>(v & 0xFF);
        buffer_[3 * i + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
        buffer_[3 * i + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
      }
    }
    if (std::fwrite(buffer_.data(), 1, buffer_.size(), file_) != buffer_.size()) return false;
    dataBytes_ += buffer_.size();
    return dataBytes_ < kMaxWavBytes;
  }

  bool finish() {
    if (!file_) return false;
    auto put32 = [](std::uint8_t* p, std::uint32_t v) {
      p[0] = static_cast<std::uint8_t>(v & 0xFF);
      p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
      p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
      p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
    };
    auto put16 = [](std::uint8_t* p, std::uint16_t v) {
      p[0] = static_cast<std::uint8_t>(v & 0xFF);
      p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    };
    std::uint8_t h[44];
    std::memcpy(h, "RIFF", 4);
    put32(h + 4, static_cast<std::uint32_t>(36 + dataBytes_));
    std::memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);
    put16(h + 20, 1);  // PCM
    put16(h + 22, 2);  // stereo
    put32(h + 24, static_cast<std::uint32_t>(rate_));
    const std::uint32_t blockAlign = static_cast<std::uint32_t>(2 * (bits_ / 8));
    put32(h + 28, static_cast<std::uint32_t>(rate_) * blockAlign);
    put16(h + 32, static_cast<std::uint16_t>(blockAlign));
    put16(h + 34, static_cast<std::uint16_t>(bits_));
    std::memcpy(h + 36, "data", 4);
    put32(h + 40, static_cast<std::uint32_t>(dataBytes_));
    bool ok = std::fseek(file_, 0, SEEK_SET) == 0 && std::fwrite(h, 1, sizeof(h), file_) == sizeof(h);
    ok = (std::fflush(file_) == 0) && ok;
    std::fclose(file_);
    file_ = nullptr;
    return ok;
  }

 private:
  std::FILE* file_ = nullptr;
  int rate_ = 48000;
  int bits_ = 24;
  std::uint64_t dataBytes_ = 0;
  std::vector<std::uint8_t> buffer_;
  Dither dither_;
};

// ---- The decoded (and optionally tempo-shifted) source the resampler pulls from -----------------
class OfflineSource {
 public:
  OfflineSource(NativeAudioDecoder* decoder, TempoStretcher* tempo, bool tempoActive, const std::atomic<bool>* cancel)
      : decoder_(decoder), tempo_(tempo), tempoActive_(tempoActive), cancel_(cancel) {
    chunk_.resize(static_cast<size_t>(kDecodeChunk) * 2);
    tempoOut_.resize(static_cast<size_t>(kTempoOut) * 2);
  }

  int readFrames(float* dst, int maxFrames) {
    int total = 0;
    while (total < maxFrames) {
      const size_t available = pend_.size() / 2 - pendPos_;
      if (available == 0) {
        if (!refill()) break;
        continue;
      }
      const int n = static_cast<int>(std::min<size_t>(available, static_cast<size_t>(maxFrames - total)));
      std::memcpy(dst + static_cast<size_t>(total) * 2, pend_.data() + pendPos_ * 2,
                  static_cast<size_t>(n) * 2 * sizeof(float));
      pendPos_ += static_cast<size_t>(n);
      total += n;
    }
    return total;
  }

  bool failed() const { return failed_; }
  const std::string& error() const { return error_; }

 private:
  void drainTempo() {
    for (;;) {
      const int n = tempo_->receive(tempoOut_.data(), kTempoOut);
      if (n <= 0) break;
      pend_.insert(pend_.end(), tempoOut_.begin(), tempoOut_.begin() + static_cast<std::ptrdiff_t>(n) * 2);
    }
  }

  bool refill() {
    pend_.clear();
    pendPos_ = 0;
    while (pend_.empty()) {
      if (eos_ || cancel_->load(std::memory_order_relaxed)) return false;
      int frames = 0;
      const auto status = decoder_->readFrames(chunk_.data(), kDecodeChunk, &frames);
      switch (status) {
        case NativeAudioDecoder::ReadStatus::Ok:
          stalls_ = 0;
          if (frames <= 0) break;
          if (tempoActive_) {
            tempo_->put(chunk_.data(), frames);
            drainTempo();
          } else {
            pend_.assign(chunk_.begin(), chunk_.begin() + static_cast<std::ptrdiff_t>(frames) * 2);
          }
          break;
        case NativeAudioDecoder::ReadStatus::EndOfStream:
          eos_ = true;
          if (tempoActive_) {
            tempo_->flush();
            drainTempo();
          }
          break;
        case NativeAudioDecoder::ReadStatus::NoData:
          if (++stalls_ > kMaxDecoderStalls) {
            failed_ = true;
            error_ = "the decoder stopped responding";
            eos_ = true;
          } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
          break;
        case NativeAudioDecoder::ReadStatus::Error:
        default:
          failed_ = true;
          error_ = decoder_->lastError().empty() ? "decode error" : decoder_->lastError();
          eos_ = true;
          break;
      }
    }
    return true;
  }

  NativeAudioDecoder* decoder_;
  TempoStretcher* tempo_;
  bool tempoActive_;
  const std::atomic<bool>* cancel_;
  std::vector<float> chunk_;
  std::vector<float> tempoOut_;
  std::vector<float> pend_;
  size_t pendPos_ = 0;  // frames already consumed from pend_
  bool eos_ = false;
  bool failed_ = false;
  int stalls_ = 0;
  std::string error_;
};

// ---- Same effect chain the live engine runs ----------------------------------------------------
struct Chain {
  ParametricEq eq;
  SubBassExciter exciter;
  StereoWidthProcessor width;
  FdnReverb reverb;
  RonovaModeDsp ronova;
  BrickwallLimiter limiter;
  float preamp = 1.0f;

  void configure(const ExportSettings& s, int rate) {
    // Targets first, then prepare(): prepare() starts every filter already settled on its target.
    for (int i = 0; i < ExportSettings::kBands; ++i) {
      eq.setBand(i, s.bands[i].freqHz, s.bands[i].gainDb, s.bands[i].q);
      eq.setBandType(i, s.bands[i].type);
    }
    exciter.setAmount(s.subBass);
    width.setWidth(s.stereoWidth);
    width.setMono(s.mono);
    reverb.setEnabled(s.reverb);
    reverb.setRoomSpace(s.roomSpace);
    ronova.setEngaged(s.ronovaEngaged, s.ronovaDeviceType);
    limiter.setPreGainDb(s.upscalerDb);
    preamp = dsp::dbToLinear(std::clamp(s.preampDb, -12.0f, 12.0f));

    eq.prepare(rate);
    exciter.prepare(rate);
    width.prepare(rate);
    reverb.prepare(rate);
    ronova.prepare(rate);
    limiter.prepare(rate);
  }

  void process(float* buf, int frames) {
    if (preamp != 1.0f) {
      for (int i = 0; i < frames * 2; ++i) buf[i] *= preamp;
    }
    eq.process(buf, frames);
    exciter.process(buf, frames);
    width.process(buf, frames);
    reverb.process(buf, frames);
    ronova.process(buf, frames);
    limiter.process(buf, frames);
  }
};

bool fileExists(const std::string& path) {
  struct stat info {};
  return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

}  // namespace

// ================================================================================================

OfflineExporter& OfflineExporter::instance() {
  static OfflineExporter* exporter = new OfflineExporter();  // intentionally leaked
  return *exporter;
}

OfflineExporter::~OfflineExporter() {
  cancel_.store(true);
  if (worker_.joinable()) worker_.join();
}

std::string OfflineExporter::lastError() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return error_;
}

void OfflineExporter::setError(const std::string& message) {
  std::lock_guard<std::mutex> lock(mutex_);
  error_ = message;
}

std::int32_t OfflineExporter::start(const ExportRequest& request) {
  if (state_.load() == Running) return RONOVA_ERR_INVALID_ARGUMENT;  // one export at a time
  if (request.inputPath.empty() || request.outputPath.empty()) return RONOVA_ERR_INVALID_ARGUMENT;
  if (!fileExists(request.inputPath)) return RONOVA_ERR_FILE_NOT_FOUND;
  if (request.format == ExportFormat::Mp3 && !Mp3Encoder::available()) return RONOVA_ERR_UNSUPPORTED;

  if (worker_.joinable()) worker_.join();  // previous run already finished
  cancel_.store(false);
  progress_.store(0);
  setError("");
  state_.store(Running, std::memory_order_release);
  worker_ = std::thread([this, request]() {
    std::string error;
    const bool ok = renderBlocking(request, &error);
    if (ok) {
      progress_.store(1000);
      state_.store(Done, std::memory_order_release);
    } else if (cancel_.load()) {
      state_.store(Cancelled, std::memory_order_release);
    } else {
      setError(error.empty() ? "export failed" : error);
      state_.store(Failed, std::memory_order_release);
    }
  });
  return RONOVA_OK;
}

void OfflineExporter::cancel() { cancel_.store(true); }

bool OfflineExporter::renderBlocking(const ExportRequest& request, std::string* error) {
  dsp::ScopedFlushToZero flushToZero;
  auto fail = [&](const std::string& message) {
    if (error) *error = message;
    XLOGE("export failed: %s", message.c_str());
    return false;
  };

  SincResampler::buildTables();

  NativeAudioDecoder decoder;
  if (!decoder.open(request.inputPath)) {
    return fail("could not open the song: " + decoder.lastError());
  }
  const int fileRate = decoder.sampleRate();
  if (fileRate <= 0) return fail("unknown sample rate");
  const int outRate = request.sampleRate > 0 ? request.sampleRate : fileRate;
  const ExportSettings& settings = request.settings;

  const float speed = std::clamp(settings.speed, 0.10f, 1.50f);
  const bool tape = settings.reverb;  // reverb on = tape-style, pitch follows speed
  const bool tempoActive = !tape && std::fabs(speed - 1.0f) > 0.001f;
  const double speedFactor = tape ? static_cast<double>(speed) : 1.0;

  // WAV files are limited to ~4 GB: refuse early instead of writing a broken file.
  const double durationSec = static_cast<double>(decoder.durationMs()) / 1000.0;
  const double outSec = durationSec / static_cast<double>(speed) + 8.0;
  const int bytesPerSample = request.format == ExportFormat::Wav24 ? 3 : 2;
  if (request.format != ExportFormat::Mp3 &&
      outSec * outRate * 2.0 * bytesPerSample > static_cast<double>(kMaxWavBytes)) {
    return fail("this song is too long for a WAV at that sample rate. Pick a lower rate, MP3 or Opus.");
  }

  // Sink.
  WavWriter wav;
  Mp3Encoder mp3;
  const bool toMp3 = request.format == ExportFormat::Mp3;
  if (toMp3) {
    std::string mp3Error;
    if (!mp3.open(request.outputPath, outRate, kMp3BitrateKbps, &mp3Error)) return fail(mp3Error);
  } else {
    const int bits = request.format == ExportFormat::Pcm16Wav ? 16 : 24;
    if (!wav.open(request.outputPath, outRate, bits)) return fail("could not create the output file");
  }

  auto chain = std::make_unique<Chain>();
  chain->configure(settings, outRate);

  TempoStretcher tempo;
  tempo.prepare(fileRate);
  if (tempoActive) tempo.setTempo(speed);
  OfflineSource source(&decoder, &tempo, tempoActive, &cancel_);

  SincResampler resampler;
  resampler.reset();
  const bool resample = tape || fileRate != outRate;
  if (resample) resampler.setRatio(static_cast<double>(fileRate) / static_cast<double>(outRate) * speedFactor);

  std::vector<float> buf(static_cast<size_t>(kBlock) * 2);
  std::vector<std::int16_t> pcm16(static_cast<size_t>(kBlock) * 2);
  Dither dither;

  auto emit = [&](const float* data, int frames) -> bool {
    if (toMp3) {
      for (int i = 0; i < frames * 2; ++i) pcm16[static_cast<size_t>(i)] = toPcm16(data[i], dither);
      return mp3.encode(pcm16.data(), frames);
    }
    return wav.write(data, frames);
  };

  // Warm-up: run silence through the chain so every smoother and filter is fully settled.
  std::fill(buf.begin(), buf.end(), 0.0f);
  for (int done = 0; done < outRate / 2; done += kBlock) chain->process(buf.data(), kBlock);

  const int latency = chain->limiter.lookaheadSamples();  // the limiter delays audio by this much
  int toSkip = latency;
  const double durationUs = static_cast<double>(decoder.durationMs()) * 1000.0;
  progress_.store(0);

  auto writeBlock = [&](float* data, int frames) -> bool {
    chain->process(data, frames);
    int offset = 0;
    if (toSkip > 0) {
      const int skip = std::min(toSkip, frames);
      toSkip -= skip;
      offset = skip;
    }
    if (offset >= frames) return true;
    return emit(data + static_cast<size_t>(offset) * 2, frames - offset);
  };

  // Main pass.
  for (;;) {
    if (cancel_.load(std::memory_order_relaxed)) return false;
    int produced = 0;
    if (resample) {
      produced = resampler.process(source, buf.data(), kBlock);
    } else {
      produced = source.readFrames(buf.data(), kBlock);
    }
    if (source.failed()) return fail(source.error());
    if (produced <= 0) break;
    if (produced < kBlock) {
      std::memset(buf.data() + static_cast<size_t>(produced) * 2, 0,
                  static_cast<size_t>(kBlock - produced) * 2 * sizeof(float));
    }
    if (!writeBlock(buf.data(), produced)) return fail("could not write the output file (storage full?)");
    if (durationUs > 0.0) {
      const double fraction = std::min(1.0, static_cast<double>(decoder.positionUs()) / durationUs);
      progress_.store(static_cast<std::int32_t>(fraction * 940.0), std::memory_order_relaxed);
    }
  }
  if (cancel_.load()) return false;

  // Tail: let the reverb ring out and flush the limiter's lookahead.
  const double reverbSeconds = settings.reverb ? (2.0 + 4.0 * static_cast<double>(settings.roomSpace)) : 0.0;
  const int tailFrames = static_cast<int>(reverbSeconds * outRate) + latency + kBlock;
  std::fill(buf.begin(), buf.end(), 0.0f);
  for (int done = 0; done < tailFrames; done += kBlock) {
    if (cancel_.load(std::memory_order_relaxed)) return false;
    std::fill(buf.begin(), buf.end(), 0.0f);
    if (!writeBlock(buf.data(), kBlock)) return fail("could not write the output file (storage full?)");
    progress_.store(940 + static_cast<std::int32_t>(55.0 * done / std::max(1, tailFrames)), std::memory_order_relaxed);
  }

  const bool finished = toMp3 ? mp3.finish() : wav.finish();
  if (!finished) return fail("could not finish the output file");
  XLOGI("export finished: %s (%d Hz)", request.outputPath.c_str(), outRate);
  return true;
}

}  // namespace ronova
