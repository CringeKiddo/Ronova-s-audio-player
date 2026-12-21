#ifndef RONOVA_OFFLINE_EXPORTER_H
#define RONOVA_OFFLINE_EXPORTER_H

// Offline ("bake it into a file") renderer.
//
//   decoder -> [SoundTouch tempo | tape speed] -> sinc resample to the chosen rate ->
//   pre-amp -> 16-band EQ -> 808 exciter -> M/S width -> FDN reverb -> Ronova mode -> volume
//   upscaler / brickwall limiter -> WAV (24-bit PCM) | MP3 (Shine) | 16-bit WAV (for the Opus encoder)
//
// It is the same DSP chain the live engine uses, fed from a settings snapshot, running on its own
// worker thread so playback and the UI are never blocked.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "ronova_export_types.h"

namespace ronova {

enum class ExportFormat : int {
  Wav24 = 0,      // final 24-bit PCM WAV
  Mp3 = 1,        // final 320 kbps MP3 (only when the Shine encoder is compiled in)
  Pcm16Wav = 2,   // temporary 16-bit WAV that the Kotlin side encodes to Opus
};

struct ExportRequest {
  std::string inputPath;
  std::string outputPath;
  ExportFormat format = ExportFormat::Wav24;
  int sampleRate = 48000;
  ExportSettings settings;
};

class OfflineExporter {
 public:
  enum State : int { Idle = 0, Running = 1, Done = 2, Failed = 3, Cancelled = 4 };

  static OfflineExporter& instance();

  // Starts a background render. Returns 0, or a negative RONOVA_ERR_* style code.
  std::int32_t start(const ExportRequest& request);
  void cancel();
  std::int32_t state() const { return state_.load(std::memory_order_acquire); }
  std::int32_t progressPermille() const { return progress_.load(std::memory_order_relaxed); }
  std::string lastError() const;

  // Synchronous render on the calling thread (the worker thread calls this; host tests do too).
  bool renderBlocking(const ExportRequest& request, std::string* error);

 private:
  OfflineExporter() = default;
  ~OfflineExporter();
  OfflineExporter(const OfflineExporter&) = delete;
  OfflineExporter& operator=(const OfflineExporter&) = delete;

  void setError(const std::string& message);

  std::atomic<std::int32_t> state_{Idle};
  std::atomic<std::int32_t> progress_{0};
  std::atomic<bool> cancel_{false};
  mutable std::mutex mutex_;
  std::string error_;
  std::thread worker_;
};

}  // namespace ronova

#endif  // RONOVA_OFFLINE_EXPORTER_H
