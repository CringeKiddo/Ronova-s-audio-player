#ifndef RONOVA_EXPORT_TYPES_H
#define RONOVA_EXPORT_TYPES_H

// A plain-data copy of every audio setting that shapes the sound. The engine records these as the
// UI changes them, and the offline exporter replays them to render a "baked" copy of the song.

namespace ronova {

struct ExportEqBand {
  float freqHz = 1000.0f;
  float gainDb = 0.0f;
  float q = 1.41f;
  int type = 0;
};

struct ExportSettings {
  static constexpr int kBands = 16;
  ExportEqBand bands[kBands];
  float preampDb = 0.0f;
  float subBass = 0.0f;
  float stereoWidth = 1.0f;
  bool mono = false;
  bool reverb = false;
  float roomSpace = 0.35f;
  float upscalerDb = 0.0f;
  float speed = 1.0f;
  bool ronovaEngaged = false;
  int ronovaDeviceType = 1;
};

}  // namespace ronova

#endif  // RONOVA_EXPORT_TYPES_H
