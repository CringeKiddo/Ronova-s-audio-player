import 'dart:async';
import 'dart:io';

import 'package:path/path.dart' as p;
import 'package:path_provider/path_provider.dart';

import '../ffi/ronova_ffi_bindings.dart';
import '../models/audio_track.dart';
import 'native_platform_service.dart';

/// File formats the "Save to Downloads" button can write.
enum ExportFormat {
  wav('WAV', 'Lossless 24-bit', 'wav'),
  mp3('MP3', '320 kbps', 'mp3'),
  opus('Opus', '320 kbps', 'opus');

  const ExportFormat(this.label, this.detail, this.extension);
  final String label;
  final String detail;
  final String extension;

  /// Sample rates the format can hold, lowest first. The last one is the highest possible.
  List<int> get sampleRates {
    switch (this) {
      case ExportFormat.wav:
        return const <int>[44100, 48000, 96000, 192000];
      case ExportFormat.mp3:
        return const <int>[32000, 44100, 48000];
      case ExportFormat.opus:
        return const <int>[24000, 48000];
    }
  }

  int get highestSampleRate => sampleRates.last;
}

String sampleRateLabel(int hz) {
  final khz = hz / 1000.0;
  return '${khz.toStringAsFixed(khz == khz.roundToDouble() ? 0 : 1)} kHz';
}

/// Outcome of one export run.
class ExportResult {
  const ExportResult.success(this.fileName)
      : ok = true,
        cancelled = false,
        message = '';
  const ExportResult.failure(this.message)
      : ok = false,
        cancelled = false,
        fileName = '';
  const ExportResult.cancelled()
      : ok = false,
        cancelled = true,
        message = '',
        fileName = '';

  final bool ok;
  final bool cancelled;
  final String message;
  final String fileName;
}

/// "Song name (RonovaE)": the default name of an exported file.
String defaultExportName(AudioTrack track) {
  var base = track.title.trim();
  if (base.isEmpty) base = p.basenameWithoutExtension(track.filePath);
  if (base.isEmpty) base = 'Ronova export';
  return '$base (RonovaE)';
}

/// Renders the song with the sound settings that are active right now (speed, reverb, EQ, upscaler,
/// Ronova Mode ...) in the native engine, then saves it to the Downloads folder.
class AudioExportService {
  AudioExportService(this._ffi);

  final RonovaFfiBindings? _ffi;

  bool get available => _ffi != null;
  bool get mp3Supported => _ffi?.exportMp3Supported ?? false;

  String? _tempPath;

  /// Asks the native renderer to stop; [export] then returns [ExportResult.cancelled].
  void cancel() => _ffi?.exportCancel();

  /// [onProgress] receives 0.0 .. 1.0. [baseName] is the file name without extension.
  Future<ExportResult> export({
    required AudioTrack track,
    required ExportFormat format,
    required int sampleRate,
    required String baseName,
    required void Function(double progress) onProgress,
  }) async {
    final ffi = _ffi;
    if (ffi == null) return const ExportResult.failure('The audio engine is not available.');

    final dir = await getTemporaryDirectory();
    final stamp = DateTime.now().millisecondsSinceEpoch;
    final tempExtension = format == ExportFormat.mp3 ? 'mp3' : 'wav';
    final tempPath = p.join(dir.path, 'ronova_export_$stamp.$tempExtension');
    _tempPath = tempPath;
    final nativeFormat = switch (format) {
      ExportFormat.wav => 0,
      ExportFormat.mp3 => 1,
      ExportFormat.opus => 2,
    };
    // Opus only supports a few rates, and the encoder input must match it.
    final rate = format.sampleRates.contains(sampleRate) ? sampleRate : format.highestSampleRate;

    final code = ffi.exportStart(
      inputPath: track.filePath,
      outputPath: tempPath,
      format: nativeFormat,
      sampleRateHz: rate,
    );
    if (code != 0) {
      await _deleteTemp();
      switch (code) {
        case -3:
          return const ExportResult.failure('The song file could not be found.');
        case -4:
          return const ExportResult.failure('MP3 is not included in this build. Use WAV or Opus.');
        default:
          return const ExportResult.failure('Another export is still running. Try again in a moment.');
      }
    }

    onProgress(0.0);
    var state = 1;
    while (state == 1) {
      await Future<void>.delayed(const Duration(milliseconds: 140));
      state = ffi.exportState;
      onProgress(ffi.exportProgress * 0.92);
    }

    if (state == 4) {
      await _deleteTemp();
      return const ExportResult.cancelled();
    }
    if (state != 2) {
      final message = ffi.exportError;
      await _deleteTemp();
      return ExportResult.failure(message.isEmpty ? 'The export failed.' : 'The export failed: $message');
    }

    onProgress(0.94);
    final saved = await NativePlatformService.instance.saveExportedAudio(
      tempPath: tempPath,
      format: format.extension,
      baseName: baseName,
    );
    await _deleteTemp();
    if (!saved.ok) return ExportResult.failure(saved.error);
    onProgress(1.0);
    return ExportResult.success(saved.name);
  }

  Future<void> _deleteTemp() async {
    final path = _tempPath;
    _tempPath = null;
    if (path == null) return;
    try {
      final file = File(path);
      if (await file.exists()) await file.delete();
    } catch (_) {
      // Leftover cache files are harmless.
    }
  }
}
