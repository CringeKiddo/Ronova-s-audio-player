#include "ronova_mp3_encoder.h"

#include <cstring>

#if defined(RONOVA_HAS_SHINE) && RONOVA_HAS_SHINE
extern "C" {
#include "layer3.h"
}
#endif

namespace ronova {

#if defined(RONOVA_HAS_SHINE) && RONOVA_HAS_SHINE

struct Mp3Encoder::Impl {
  shine_t shine = nullptr;
  std::FILE* file = nullptr;
  int samplesPerPass = 1152;  // per channel
  std::vector<std::int16_t> pending;  // interleaved stereo waiting for a full pass
};

bool Mp3Encoder::available() { return true; }

Mp3Encoder::Mp3Encoder() : impl_(new Impl()) {}

Mp3Encoder::~Mp3Encoder() {
  if (impl_->shine) shine_close(impl_->shine);
  if (impl_->file) std::fclose(impl_->file);
}

bool Mp3Encoder::open(const std::string& path, int sampleRate, int bitrateKbps, std::string* error) {
  if (shine_check_config(sampleRate, bitrateKbps) < 0) {
    if (error) *error = "MP3 supports 32, 44.1 or 48 kHz at the chosen bitrate only";
    return false;
  }
  shine_config_t config;
  std::memset(&config, 0, sizeof(config));
  shine_set_config_mpeg_defaults(&config.mpeg);
  config.wave.channels = 2;
  config.wave.samplerate = sampleRate;
  config.mpeg.mode = 0;  // plain stereo (STEREO = 0 in Shine's mode enum)
  config.mpeg.bitr = bitrateKbps;
  impl_->shine = shine_initialise(&config);
  if (!impl_->shine) {
    if (error) *error = "MP3 encoder failed to start";
    return false;
  }
  impl_->samplesPerPass = shine_samples_per_pass(impl_->shine);
  if (impl_->samplesPerPass <= 0) impl_->samplesPerPass = 1152;
  impl_->file = std::fopen(path.c_str(), "wb");
  if (!impl_->file) {
    if (error) *error = "could not create the MP3 file";
    return false;
  }
  impl_->pending.reserve(static_cast<size_t>(impl_->samplesPerPass) * 4);
  return true;
}

bool Mp3Encoder::encode(const std::int16_t* interleaved, int frames) {
  if (!impl_->shine || !impl_->file || frames <= 0) return impl_->shine != nullptr;
  impl_->pending.insert(impl_->pending.end(), interleaved, interleaved + static_cast<size_t>(frames) * 2);
  const size_t pass = static_cast<size_t>(impl_->samplesPerPass) * 2;
  size_t offset = 0;
  while (impl_->pending.size() - offset >= pass) {
    int written = 0;
    unsigned char* data = shine_encode_buffer_interleaved(impl_->shine, impl_->pending.data() + offset, &written);
    if (written > 0 && data) {
      if (std::fwrite(data, 1, static_cast<size_t>(written), impl_->file) != static_cast<size_t>(written)) return false;
    }
    offset += pass;
  }
  if (offset > 0) impl_->pending.erase(impl_->pending.begin(), impl_->pending.begin() + static_cast<std::ptrdiff_t>(offset));
  return true;
}

bool Mp3Encoder::finish() {
  if (!impl_->shine || !impl_->file) return false;
  const size_t pass = static_cast<size_t>(impl_->samplesPerPass) * 2;
  if (!impl_->pending.empty()) {
    impl_->pending.resize(pass, 0);  // pad the last block with silence
    int written = 0;
    unsigned char* data = shine_encode_buffer_interleaved(impl_->shine, impl_->pending.data(), &written);
    if (written > 0 && data) std::fwrite(data, 1, static_cast<size_t>(written), impl_->file);
    impl_->pending.clear();
  }
  int written = 0;
  unsigned char* data = shine_flush(impl_->shine, &written);
  if (written > 0 && data) std::fwrite(data, 1, static_cast<size_t>(written), impl_->file);
  const bool ok = std::fflush(impl_->file) == 0;
  std::fclose(impl_->file);
  impl_->file = nullptr;
  shine_close(impl_->shine);
  impl_->shine = nullptr;
  return ok;
}

#else  // ---- Shine not available in this build ------------------------------------------------

struct Mp3Encoder::Impl {};

bool Mp3Encoder::available() { return false; }
Mp3Encoder::Mp3Encoder() : impl_(new Impl()) {}
Mp3Encoder::~Mp3Encoder() = default;

bool Mp3Encoder::open(const std::string&, int, int, std::string* error) {
  if (error) *error = "MP3 encoding is not included in this build. Use WAV or Opus.";
  return false;
}
bool Mp3Encoder::encode(const std::int16_t*, int) { return false; }
bool Mp3Encoder::finish() { return false; }

#endif

}  // namespace ronova
