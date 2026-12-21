#ifndef RONOVA_MP3_ENCODER_H
#define RONOVA_MP3_ENCODER_H

// Optional MP3 encoder (the Shine fixed-point encoder). It is only compiled in when CI fetched
// Shine AND the host compile check passed (see native/CMakeLists.txt). Otherwise available() is
// false and MP3 export reports a friendly error instead of breaking the build.

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace ronova {

class Mp3Encoder {
 public:
  static bool available();

  Mp3Encoder();
  ~Mp3Encoder();
  Mp3Encoder(const Mp3Encoder&) = delete;
  Mp3Encoder& operator=(const Mp3Encoder&) = delete;

  // Opens the output file. sampleRate must be 32000, 44100 or 48000. bitrateKbps e.g. 320.
  bool open(const std::string& path, int sampleRate, int bitrateKbps, std::string* error);
  // Interleaved stereo 16-bit PCM.
  bool encode(const std::int16_t* interleaved, int frames);
  // Flushes the last frames and closes the file.
  bool finish();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ronova

#endif  // RONOVA_MP3_ENCODER_H
