import 'dart:async';
import 'dart:io';

import 'package:flutter/foundation.dart' show listEquals;
import 'package:flutter/material.dart';
import 'package:video_player/video_player.dart';

/// True when [path] points at a video file (used to tell video wallpapers from photos).
bool isVideoPath(String? path) {
  if (path == null) return false;
  final lower = path.toLowerCase();
  const extensions = <String>['.mp4', '.m4v', '.mov', '.webm', '.mkv', '.3gp', '.avi'];
  for (final ext in extensions) {
    if (lower.endsWith(ext)) return true;
  }
  return false;
}

/// Muted, looping, edge-to-edge (BoxFit.cover) video wallpaper.
///
/// * Never takes audio focus (`mixWithOthers` + volume 0), so it can't interrupt the music engine.
/// * Pauses while the app is in the background and resumes when it comes back.
/// * Falls back to an empty box if the file can't be decoded.
class VideoBackground extends StatefulWidget {
  const VideoBackground({super.key, required this.path});

  final String path;

  @override
  State<VideoBackground> createState() => _VideoBackgroundState();
}

class _VideoBackgroundState extends State<VideoBackground> with WidgetsBindingObserver {
  VideoPlayerController? _controller;
  bool _ready = false;
  bool _failed = false;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _open();
  }

  @override
  void didUpdateWidget(VideoBackground oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.path != widget.path) {
      _close();
      _open();
    }
  }

  Future<void> _open() async {
    final controller = VideoPlayerController.file(
      File(widget.path),
      videoPlayerOptions: VideoPlayerOptions(mixWithOthers: true),
    );
    _controller = controller;
    _ready = false;
    _failed = false;
    try {
      await controller.initialize();
      if (!mounted || _controller != controller) {
        await controller.dispose();
        return;
      }
      await controller.setLooping(true);
      await controller.setVolume(0);
      await controller.play();
      setState(() => _ready = true);
    } catch (_) {
      if (mounted && _controller == controller) setState(() => _failed = true);
    }
  }

  void _close() {
    final old = _controller;
    _controller = null;
    _ready = false;
    old?.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    final controller = _controller;
    if (controller == null || !_ready) return;
    if (state == AppLifecycleState.resumed) {
      controller.play();
    } else if (state == AppLifecycleState.paused || state == AppLifecycleState.hidden) {
      controller.pause();
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _close();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final controller = _controller;
    if (_failed || controller == null || !_ready) return const SizedBox.expand();
    final size = controller.value.size;
    if (size.isEmpty) return const SizedBox.expand();
    return RepaintBoundary(
      child: ClipRect(
        child: SizedBox.expand(
          child: FittedBox(
            fit: BoxFit.cover,
            child: SizedBox(width: size.width, height: size.height, child: VideoPlayer(controller)),
          ),
        ),
      ),
    );
  }
}

/// Muted video wallpaper that plays several videos one after another and cross-fades between them.
///
/// * The next video is opened shortly before the current one ends, so the switch is instant.
/// * A video that cannot be decoded is skipped.
/// * With a single path it simply loops (same as [VideoBackground]).
/// * Never takes audio focus and pauses while the app is in the background.
class VideoPlaylistBackground extends StatefulWidget {
  const VideoPlaylistBackground({super.key, required this.paths});

  final List<String> paths;

  @override
  State<VideoPlaylistBackground> createState() => _VideoPlaylistBackgroundState();
}

class _VideoPlaylistBackgroundState extends State<VideoPlaylistBackground>
    with WidgetsBindingObserver, SingleTickerProviderStateMixin {
  static const Duration _preloadLead = Duration(milliseconds: 3200);
  static const Duration _endSlack = Duration(milliseconds: 140);

  late final AnimationController _fade = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 750),
    value: 0.0,
  );

  VideoPlayerController? _current;
  VideoPlayerController? _outgoing;
  VideoPlayerController? _next;
  int _index = 0;
  int _nextIndex = -1;
  int _generation = 0;
  bool _preloading = false;
  bool _advancing = false;
  bool _appPaused = false;

  bool get _loopsSingle => widget.paths.length <= 1;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _fade.addStatusListener(_onFadeStatus);
    unawaited(_start());
  }

  @override
  void didUpdateWidget(VideoPlaylistBackground oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (!listEquals(oldWidget.paths, widget.paths)) {
      _releaseAll();
      unawaited(_start());
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _generation++;
    _fade.removeStatusListener(_onFadeStatus);
    _releaseAll();
    _fade.dispose();
    super.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    final controller = _current;
    if (state == AppLifecycleState.resumed) {
      _appPaused = false;
      controller?.play();
    } else if (state == AppLifecycleState.paused || state == AppLifecycleState.hidden) {
      _appPaused = true;
      controller?.pause();
    }
  }

  // ---- Controller plumbing ---------------------------------------------------------------------

  void _releaseAll() {
    _generation++;
    _preloading = false;
    _advancing = false;
    for (final controller in <VideoPlayerController?>[_current, _outgoing, _next]) {
      controller?.removeListener(_onTick);
      controller?.dispose();
    }
    _current = null;
    _outgoing = null;
    _next = null;
    _nextIndex = -1;
    _fade.value = 0.0;
  }

  /// Opens and initialises paths[index]; null when the file is missing or cannot be decoded.
  Future<VideoPlayerController?> _open(int index) async {
    if (index < 0 || index >= widget.paths.length) return null;
    final controller = VideoPlayerController.file(
      File(widget.paths[index]),
      videoPlayerOptions: VideoPlayerOptions(mixWithOthers: true),
    );
    try {
      await controller.initialize();
      await controller.setVolume(0);
      await controller.setLooping(_loopsSingle);
      return controller;
    } catch (_) {
      await controller.dispose();
      return null;
    }
  }

  /// First usable video, starting at [from] and skipping broken ones.
  Future<({VideoPlayerController controller, int index})?> _openFrom(int from) async {
    final count = widget.paths.length;
    for (var attempt = 0; attempt < count; attempt++) {
      final index = (from + attempt) % count;
      final controller = await _open(index);
      if (controller != null) return (controller: controller, index: index);
    }
    return null;
  }

  Future<void> _start() async {
    final generation = _generation;
    if (widget.paths.isEmpty) return;
    final opened = await _openFrom(0);
    if (opened == null) return;
    if (!mounted || generation != _generation) {
      await opened.controller.dispose();
      return;
    }
    _index = opened.index;
    _current = opened.controller;
    _current!.addListener(_onTick);
    if (!_appPaused) await _current!.play();
    if (!mounted || generation != _generation) return;
    setState(() {});
    _fade.forward(from: 0.0);
  }

  void _onTick() {
    final controller = _current;
    if (controller == null || _loopsSingle || _advancing) return;
    final value = controller.value;
    if (!value.isInitialized) return;
    if (value.hasError) {
      unawaited(_advance());
      return;
    }
    final duration = value.duration;
    if (duration <= Duration.zero) return;
    final remaining = duration - value.position;
    if (_next == null && !_preloading && remaining <= _preloadLead) {
      unawaited(_preloadNext());
    }
    if (remaining <= _endSlack) unawaited(_advance());
  }

  Future<void> _preloadNext() async {
    if (_preloading) return;
    _preloading = true;
    final generation = _generation;
    final opened = await _openFrom((_index + 1) % widget.paths.length);
    _preloading = false;
    if (opened == null) return;
    if (!mounted || generation != _generation) {
      await opened.controller.dispose();
      return;
    }
    _next = opened.controller;
    _nextIndex = opened.index;
  }

  Future<void> _advance() async {
    if (_advancing) return;
    _advancing = true;
    final generation = _generation;
    try {
      var incoming = _next;
      var incomingIndex = _nextIndex;
      _next = null;
      _nextIndex = -1;
      if (incoming == null) {
        final opened = await _openFrom((_index + 1) % widget.paths.length);
        if (opened == null) return;
        incoming = opened.controller;
        incomingIndex = opened.index;
      }
      if (!mounted || generation != _generation) {
        await incoming.dispose();
        return;
      }
      final old = _current;
      old?.removeListener(_onTick);
      _outgoing?.dispose();
      _outgoing = old;
      _current = incoming;
      _index = incomingIndex;
      incoming.addListener(_onTick);
      if (!_appPaused) await incoming.play();
      if (!mounted || generation != _generation) return;
      setState(() {});
      _fade.forward(from: 0.0);
    } finally {
      if (generation == _generation) _advancing = false;
    }
  }

  void _onFadeStatus(AnimationStatus status) {
    if (status != AnimationStatus.completed) return;
    final old = _outgoing;
    if (old == null) return;
    _outgoing = null;
    old.dispose();
    if (mounted) setState(() {});
  }

  // ---- Build ----------------------------------------------------------------------------------------

  Widget _view(VideoPlayerController controller) {
    final size = controller.value.size;
    if (size.isEmpty) return const SizedBox.expand();
    return RepaintBoundary(
      child: ClipRect(
        child: SizedBox.expand(
          child: FittedBox(
            fit: BoxFit.cover,
            child: SizedBox(width: size.width, height: size.height, child: VideoPlayer(controller)),
          ),
        ),
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final current = _current;
    if (current == null) return const SizedBox.expand();
    final outgoing = _outgoing;
    return Stack(
      fit: StackFit.expand,
      children: <Widget>[
        if (outgoing != null) _view(outgoing),
        FadeTransition(opacity: _fade, child: _view(current)),
      ],
    );
  }
}
