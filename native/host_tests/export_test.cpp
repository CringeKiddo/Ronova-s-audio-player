// Offline exporter test: uses the fake 10 s, 44.1 kHz, 1 kHz-sine "mp3" from fmock/fake_media.cpp.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>
#include <vector>

#include "ronova_dsp_bridge.h"

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; std::printf("FAIL: "); } else std::printf("ok:   "); std::printf(__VA_ARGS__); std::printf("\n"); } while (0)

struct Wav { int rate = 0, bits = 0, channels = 0; std::vector<float> samples; bool ok = false; };

static Wav readWav(const char* path) {
  Wav w;
  std::ifstream f(path, std::ios::binary);
  std::vector<unsigned char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) != 0 || std::memcmp(d.data() + 8, "WAVEfmt ", 8) != 0) return w;
  auto u32 = [&](size_t o) { return (uint32_t)d[o] | ((uint32_t)d[o+1] << 8) | ((uint32_t)d[o+2] << 16) | ((uint32_t)d[o+3] << 24); };
  auto u16 = [&](size_t o) { return (uint32_t)d[o] | ((uint32_t)d[o+1] << 8); };
  w.channels = (int)u16(22); w.rate = (int)u32(24); w.bits = (int)u16(34);
  uint32_t dataBytes = u32(40);
  if (std::memcmp(d.data() + 36, "data", 4) != 0 || dataBytes + 44 != d.size()) { std::printf("header/data size mismatch: %u vs %zu\n", dataBytes, d.size() - 44); return w; }
  size_t bps = w.bits / 8;
  for (size_t o = 44; o + bps <= d.size(); o += bps) {
    int32_t v = 0;
    if (bps == 3) { v = d[o] | (d[o+1] << 8) | (d[o+2] << 16); if (v & 0x800000) v |= ~0xFFFFFF; w.samples.push_back(v / 8388608.0f); }
    else { v = (int16_t)(d[o] | (d[o+1] << 8)); w.samples.push_back(v / 32768.0f); }
  }
  w.ok = true; return w;
}

static double zeroCrossFreq(const Wav& w, double startSec, double lenSec) {
  size_t a = (size_t)(startSec * w.rate), n = (size_t)(lenSec * w.rate); int zc = 0;
  for (size_t i = a + 1; i < a + n && 2 * i < w.samples.size(); ++i) if (w.samples[2*(i-1)] < 0 && w.samples[2*i] >= 0) ++zc;
  return zc / lenSec;
}
static double peak(const Wav& w, double startSec, double lenSec) {
  size_t a = (size_t)(startSec * w.rate), n = (size_t)(lenSec * w.rate); double pk = 0;
  for (size_t i = a; i < a + n && 2 * i < w.samples.size(); ++i) pk = std::max<double>(pk, std::fabs(w.samples[2*i]));
  return pk;
}

static bool runExport(const char* out, int fmt, int rate, std::string* err = nullptr) {
  { std::ofstream f("/tmp/ronova_fake.mp3", std::ios::binary); f << "fake audio bytes"; }
  int32_t r = ronova_export_start("/tmp/ronova_fake.mp3", out, fmt, rate);
  if (r != 0) { if (err) *err = "start rc=" + std::to_string(r); return false; }
  int last = 0;
  for (int i = 0; i < 6000; ++i) {
    int st = ronova_export_state();
    int pr = ronova_export_progress_permille();
    if (pr < last - 0) { std::printf("progress went backwards %d -> %d\n", last, pr); }
    last = pr;
    if (st != 1) { if (st != 2 && err) *err = ronova_export_error(); return st == 2; }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

int main() {
  // --- Plain export, 24-bit WAV @ 192 kHz, all effects off --------------------------------------
  ronova_set_speed(1.0f); ronova_set_reverb_enabled(0);
  CHECK(runExport("/tmp/ronova_e1.wav", 0, 192000), "24-bit 192 kHz export finished");
  { Wav w = readWav("/tmp/ronova_e1.wav");
    CHECK(w.ok && w.rate == 192000 && w.bits == 24 && w.channels == 2, "header: %d Hz, %d bit, %d ch", w.rate, w.bits, w.channels);
    double sec = w.samples.size() / 2.0 / w.rate;
    CHECK(std::fabs(sec - 10.0) < 0.25, "length %.3f s (want ~10)", sec);
    CHECK(std::fabs(zeroCrossFreq(w, 3.0, 1.0) - 1000.0) < 20.0, "tone survives 44.1k->192k: %.0f Hz", zeroCrossFreq(w, 3.0, 1.0));
    double pk = peak(w, 3.0, 1.0);
    CHECK(pk > 0.45 && pk < 0.52, "level preserved: peak %.3f", pk);
  }
  // --- 16-bit WAV @ 48 kHz (the Opus feed) -----------------------------------------------------
  CHECK(runExport("/tmp/ronova_e2.wav", 2, 48000), "16-bit 48 kHz export finished");
  { Wav w = readWav("/tmp/ronova_e2.wav");
    CHECK(w.ok && w.rate == 48000 && w.bits == 16, "header: %d Hz, %d bit", w.rate, w.bits);
    CHECK(std::fabs(zeroCrossFreq(w, 2.0, 1.0) - 1000.0) < 20.0, "tone at 48k: %.0f Hz", zeroCrossFreq(w, 2.0, 1.0));
  }
  // --- Upscaler gain gets baked in ---------------------------------------------------------------
  ronova_set_volume_upscaler_gain(12.0f);
  CHECK(runExport("/tmp/ronova_e3.wav", 0, 48000), "upscaler export finished");
  { Wav w = readWav("/tmp/ronova_e3.wav"); double pk = peak(w, 3.0, 1.0);
    CHECK(pk > 0.9 && pk <= 0.9886, "+12 dB gain baked in and limited to the ceiling: peak %.4f", pk); }
  ronova_set_volume_upscaler_gain(0.0f);
  // --- Tape mode: reverb on + 0.8x lowers the pitch and lengthens the file ---------------------
  ronova_set_speed(0.8f); ronova_set_reverb_enabled(1); ronova_set_room_space(0.2f);
  CHECK(runExport("/tmp/ronova_e4.wav", 0, 48000), "tape-mode export finished");
  { Wav w = readWav("/tmp/ronova_e4.wav"); double sec = w.samples.size() / 2.0 / w.rate;
    CHECK(sec > 12.5 + 2.8 && sec < 12.5 + 3.5, "0.8x tape length incl. reverb tail: %.2f s", sec);
    CHECK(std::fabs(zeroCrossFreq(w, 3.0, 1.0) - 800.0) < 40.0, "pitch followed speed: %.0f Hz", zeroCrossFreq(w, 3.0, 1.0)); }
  // --- Tempo mode: reverb off + 0.8x keeps the pitch --------------------------------------------
  ronova_set_reverb_enabled(0);
  CHECK(runExport("/tmp/ronova_e5.wav", 0, 44100), "tempo-mode export finished");
  { Wav w = readWav("/tmp/ronova_e5.wav"); double sec = w.samples.size() / 2.0 / w.rate;
    CHECK(sec > 11.5 && sec < 13.5, "0.8x tempo length: %.2f s", sec); }
  // --- Mono mode and cancel ----------------------------------------------------------------------
  ronova_set_speed(1.0f); ronova_set_mono_mode(1);
  CHECK(runExport("/tmp/ronova_e6.wav", 0, 48000), "mono-mode export finished");
  ronova_set_mono_mode(0);
  // --- MP3 is optional ---------------------------------------------------------------------------
  std::string err;
  bool mp3 = runExport("/tmp/ronova_e7.mp3", 1, 48000, &err);
  CHECK(ronova_export_mp3_supported() == 1 ? mp3 : !mp3, "mp3: supported=%d result=%d (%s)", ronova_export_mp3_supported(), (int)mp3, err.c_str());
  // --- Cancel -----------------------------------------------------------------------------------
  { std::ofstream f("/tmp/ronova_fake.mp3", std::ios::binary); f << "fake audio bytes"; }
  ronova_export_start("/tmp/ronova_fake.mp3", "/tmp/ronova_e8.wav", 0, 192000); ronova_export_cancel();
  int st = 1; for (int i = 0; i < 500 && st == 1; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); st = ronova_export_state(); }
  CHECK(st == 4, "cancel -> state %d (4 = cancelled)", st);
  CHECK(ronova_export_start("/nonexistent.mp3", "/tmp/x.wav", 0, 48000) == RONOVA_ERR_FILE_NOT_FOUND, "missing input rejected");
  std::printf(failures ? "\n%d FAILURES\n" : "\nALL EXPORT TESTS PASSED\n", failures);
  return failures ? 1 : 0;
}
