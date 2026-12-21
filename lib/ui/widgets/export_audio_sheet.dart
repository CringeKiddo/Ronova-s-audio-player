import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/models/audio_track.dart';
import '../../core/providers/app_providers.dart';
import '../../core/providers/audio_library_provider.dart';
import '../../core/providers/theme_settings_provider.dart';
import '../../core/services/audio_export_service.dart';
import '../../core/theme/ronova_palette.dart';
import 'glass_sheet.dart';
import 'ronova_widgets.dart';

/// Opens the "Save to Downloads" sheet for [track]. The file is rendered with the sound settings
/// that are active right now, so reverb, speed, EQ, the volume upscaler and Ronova Mode end up in it.
Future<void> showExportSheet(BuildContext context, AudioTrack track) {
  return showGlassSheet(
    context,
    heightFactor: 0.8,
    builder: (_) => _ExportSheet(track: track),
  );
}

class _ExportSheet extends ConsumerStatefulWidget {
  const _ExportSheet({required this.track});

  final AudioTrack track;

  @override
  ConsumerState<_ExportSheet> createState() => _ExportSheetState();
}

class _ExportSheetState extends ConsumerState<_ExportSheet> {
  late final TextEditingController _name = TextEditingController(text: defaultExportName(widget.track));
  late final AudioExportService _service = AudioExportService(ref.read(ffiBindingsProvider));
  final ValueNotifier<double> _progress = ValueNotifier<double>(0.0);

  ExportFormat _format = ExportFormat.wav;
  int _sampleRate = ExportFormat.wav.highestSampleRate;
  bool _running = false;
  String? _doneName;
  String? _error;

  @override
  void dispose() {
    if (_running) _service.cancel();
    _name.dispose();
    _progress.dispose();
    super.dispose();
  }

  void _pickFormat(ExportFormat format) {
    if (_running || format == _format) return;
    HapticFeedback.selectionClick();
    setState(() {
      _format = format;
      _sampleRate = format.highestSampleRate;  // always default to the highest possible rate
      _doneName = null;
      _error = null;
    });
  }

  Future<void> _start() async {
    if (_running) return;
    FocusScope.of(context).unfocus();
    HapticFeedback.mediumImpact();
    var base = _name.text.trim();
    if (base.isEmpty) base = defaultExportName(widget.track);
    setState(() {
      _running = true;
      _doneName = null;
      _error = null;
    });
    _progress.value = 0.0;
    final result = await _service.export(
      track: widget.track,
      format: _format,
      sampleRate: _sampleRate,
      baseName: base,
      onProgress: (value) {
        if (mounted) _progress.value = value;
      },
    );
    if (!mounted) return;
    setState(() {
      _running = false;
      if (result.ok) {
        _doneName = result.fileName;
        HapticFeedback.heavyImpact();
      } else if (!result.cancelled) {
        _error = result.message;
      }
    });
  }

  String _soundSummary(({double speed, bool reverb, double gain, bool ronova}) s) {
    final parts = <String>[
      if ((s.speed - 1.0).abs() > 0.001) 'Speed ${s.speed.toStringAsFixed(2)}x',
      if (s.reverb) 'Reverb',
      if (s.gain > 0.05) '+${s.gain.toStringAsFixed(1)} dB upscaler',
      if (s.ronova) 'Ronova Mode',
      'EQ',
    ];
    return parts.join('  \u00B7  ');
  }

  @override
  Widget build(BuildContext context) {
    final p = ref.watch(ronovaPaletteProvider);
    final sound = ref.watch(
      audioLibraryProvider.select(
        (s) => (speed: s.speed, reverb: s.reverbEnabled, gain: s.upscalerGainDb, ronova: s.ronovaModeActive),
      ),
    );
    final mp3Available = _service.mp3Supported;

    Widget sectionLabel(String text) => Padding(
          padding: const EdgeInsets.only(top: 18, bottom: 8),
          child: Text(text, style: TextStyle(fontSize: 12.5, fontWeight: FontWeight.w700, color: p.textMuted, letterSpacing: 0.4)),
        );

    return SingleChildScrollView(
      physics: const BouncingScrollPhysics(),
      padding: const EdgeInsets.fromLTRB(22, 6, 22, 24),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: <Widget>[
          Row(
            children: <Widget>[
              GradientIcon(Icons.download_rounded, gradient: p.accentGradient, size: 26),
              const SizedBox(width: 10),
              Expanded(child: Text('Save to Downloads', style: RonovaFonts.display(size: 22, color: p.textPrimary))),
            ],
          ),
          const SizedBox(height: 6),
          Text(
            'Saves a new copy with your current sound baked in: ${_soundSummary(sound)}.',
            style: TextStyle(fontSize: 13, height: 1.4, color: p.textSecondary),
          ),
          sectionLabel('FILE NAME'),
          TextField(
            controller: _name,
            enabled: !_running,
            cursorColor: p.primary,
            style: TextStyle(color: p.textPrimary, fontSize: 15.5),
            decoration: InputDecoration(
              isDense: true,
              filled: true,
              fillColor: p.surface,
              suffixText: '.${_format.extension}',
              suffixStyle: TextStyle(color: p.textMuted, fontWeight: FontWeight.w600),
              contentPadding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
              border: OutlineInputBorder(borderRadius: BorderRadius.circular(16), borderSide: BorderSide(color: p.border)),
              enabledBorder: OutlineInputBorder(borderRadius: BorderRadius.circular(16), borderSide: BorderSide(color: p.border)),
              focusedBorder: OutlineInputBorder(borderRadius: BorderRadius.circular(16), borderSide: BorderSide(color: p.primary, width: 1.4)),
              disabledBorder: OutlineInputBorder(borderRadius: BorderRadius.circular(16), borderSide: BorderSide(color: p.border)),
            ),
          ),
          sectionLabel('FORMAT'),
          Row(
            children: <Widget>[
              for (final format in ExportFormat.values) ...<Widget>[
                Expanded(
                  child: _ChoiceTile(
                    title: format.label,
                    subtitle: format == ExportFormat.mp3 && !mp3Available ? 'Not in this build' : format.detail,
                    selected: _format == format,
                    enabled: !_running && (format != ExportFormat.mp3 || mp3Available),
                    onTap: () => _pickFormat(format),
                  ),
                ),
                if (format != ExportFormat.values.last) const SizedBox(width: 8),
              ],
            ],
          ),
          sectionLabel('SAMPLE RATE'),
          Wrap(
            spacing: 8,
            runSpacing: 8,
            children: <Widget>[
              for (final rate in _format.sampleRates)
                _RateChip(
                  label: rate == _format.highestSampleRate ? '${sampleRateLabel(rate)}  \u00B7  max' : sampleRateLabel(rate),
                  selected: rate == _sampleRate,
                  enabled: !_running,
                  onTap: () {
                    HapticFeedback.selectionClick();
                    setState(() => _sampleRate = rate);
                  },
                ),
            ],
          ),
          const SizedBox(height: 22),
          AnimatedSize(
            duration: const Duration(milliseconds: 260),
            curve: Curves.easeOutCubic,
            alignment: Alignment.topCenter,
            child: _running ? _progressBlock(p) : _resultBlock(p),
          ),
          const SizedBox(height: 6),
          _running ? _cancelButton(p) : _saveButton(p),
          const SizedBox(height: 8),
          Text(
            'Long songs at 192 kHz can take a minute. Keep the app open while it renders.',
            textAlign: TextAlign.center,
            style: TextStyle(fontSize: 11.5, color: p.textMuted),
          ),
        ],
      ),
    );
  }

  Widget _progressBlock(RonovaPalette p) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 14),
      child: ValueListenableBuilder<double>(
        valueListenable: _progress,
        builder: (context, value, _) {
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: <Widget>[
              Row(
                children: <Widget>[
                  Expanded(
                    child: Text(
                      value >= 0.93 ? 'Saving to Downloads\u2026' : 'Rendering your sound\u2026',
                      style: TextStyle(fontSize: 13.5, fontWeight: FontWeight.w700, color: p.textPrimary),
                    ),
                  ),
                  Text('${(value * 100).round()}%', style: TextStyle(fontSize: 13.5, fontWeight: FontWeight.w800, color: p.accentText)),
                ],
              ),
              const SizedBox(height: 10),
              ClipRRect(
                borderRadius: BorderRadius.circular(6),
                child: LinearProgressIndicator(
                  value: value.clamp(0.0, 1.0).toDouble(),
                  minHeight: 8,
                  color: p.primary,
                  backgroundColor: p.textMuted.withValues(alpha: 0.25),
                ),
              ),
            ],
          );
        },
      ),
    );
  }

  Widget _resultBlock(RonovaPalette p) {
    final done = _doneName;
    final error = _error;
    if (done == null && error == null) return const SizedBox(width: double.infinity);
    final good = done != null;
    final color = good ? const Color(0xFF4ADE80) : const Color(0xFFFF5A6E);
    return Container(
      margin: const EdgeInsets.only(bottom: 14),
      padding: const EdgeInsets.all(14),
      decoration: BoxDecoration(
        borderRadius: BorderRadius.circular(16),
        color: color.withValues(alpha: 0.12),
        border: Border.all(color: color.withValues(alpha: 0.5)),
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: <Widget>[
          Icon(good ? Icons.check_circle_rounded : Icons.error_outline_rounded, color: color, size: 22),
          const SizedBox(width: 10),
          Expanded(
            child: Text(
              good ? 'Saved to Downloads as\n$done' : (error ?? ''),
              style: TextStyle(fontSize: 13.5, height: 1.4, color: p.textPrimary),
            ),
          ),
        ],
      ),
    );
  }

  Widget _saveButton(RonovaPalette p) {
    return PressableScale(
      scale: 0.97,
      onTap: _start,
      child: Container(
        height: 54,
        alignment: Alignment.center,
        decoration: BoxDecoration(
          borderRadius: BorderRadius.circular(27),
          gradient: p.accentGradient,
        ),
        child: Row(
          mainAxisSize: MainAxisSize.min,
          children: <Widget>[
            Icon(Icons.download_rounded, size: 22, color: p.onAccent),
            const SizedBox(width: 8),
            Text(
              _doneName != null ? 'Save another copy' : 'Save to Downloads',
              style: TextStyle(fontSize: 15.5, fontWeight: FontWeight.w800, color: p.onAccent),
            ),
          ],
        ),
      ),
    );
  }

  Widget _cancelButton(RonovaPalette p) {
    return PressableScale(
      scale: 0.97,
      onTap: () {
        HapticFeedback.selectionClick();
        _service.cancel();
      },
      child: Container(
        height: 54,
        alignment: Alignment.center,
        decoration: BoxDecoration(
          borderRadius: BorderRadius.circular(27),
          border: Border.all(color: p.border),
          color: p.surface,
        ),
        child: Text('Cancel', style: TextStyle(fontSize: 15.5, fontWeight: FontWeight.w700, color: p.textPrimary)),
      ),
    );
  }
}

class _ChoiceTile extends ConsumerWidget {
  const _ChoiceTile({
    required this.title,
    required this.subtitle,
    required this.selected,
    required this.enabled,
    required this.onTap,
  });

  final String title;
  final String subtitle;
  final bool selected;
  final bool enabled;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final p = ref.watch(ronovaPaletteProvider);
    return Opacity(
      opacity: enabled ? 1.0 : 0.45,
      child: PressableScale(
        scale: 0.96,
        onTap: enabled ? onTap : null,
        child: AnimatedContainer(
          duration: const Duration(milliseconds: 220),
          curve: Curves.easeOutCubic,
          padding: const EdgeInsets.symmetric(vertical: 12, horizontal: 8),
          decoration: BoxDecoration(
            borderRadius: BorderRadius.circular(16),
            gradient: selected ? p.gradient(alpha: 0.24) : null,
            color: selected ? null : p.surface,
            border: Border.all(color: selected ? p.primary : p.border, width: selected ? 1.5 : 1.0),
          ),
          child: Column(
            children: <Widget>[
              Text(title, style: TextStyle(fontSize: 15, fontWeight: FontWeight.w800, color: selected ? p.accentText : p.textPrimary)),
              const SizedBox(height: 2),
              Text(subtitle, maxLines: 1, overflow: TextOverflow.ellipsis, style: TextStyle(fontSize: 11, color: p.textMuted)),
            ],
          ),
        ),
      ),
    );
  }
}

class _RateChip extends ConsumerWidget {
  const _RateChip({required this.label, required this.selected, required this.enabled, required this.onTap});

  final String label;
  final bool selected;
  final bool enabled;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final p = ref.watch(ronovaPaletteProvider);
    return Opacity(
      opacity: enabled ? 1.0 : 0.45,
      child: PressableScale(
        scale: 0.94,
        onTap: enabled ? onTap : null,
        child: AnimatedContainer(
          duration: const Duration(milliseconds: 220),
          curve: Curves.easeOutCubic,
          padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 9),
          decoration: BoxDecoration(
            borderRadius: BorderRadius.circular(18),
            gradient: selected ? p.accentGradient : null,
            color: selected ? null : p.surface,
            border: Border.all(color: selected ? Colors.transparent : p.border),
          ),
          child: Text(
            label,
            style: TextStyle(fontSize: 13, fontWeight: FontWeight.w700, color: selected ? p.onAccent : p.textPrimary),
          ),
        ),
      ),
    );
  }
}
