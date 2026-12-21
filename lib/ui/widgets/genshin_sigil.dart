import 'dart:math' as math;

import 'package:flutter/material.dart';

/// Animated, softly floating "vision" sigil used instead of a plain music note on songs that have
/// no cover art: a glowing concave star inside a slowly turning ring, with little sparkles that
/// drift upwards.
///
/// Performance: one cheap [CustomPainter] (no blur filters), one ticker, its own repaint layer.
/// Small sizes (song list rows) automatically use a lighter version with fewer particles.
class GenshinSigil extends StatefulWidget {
  const GenshinSigil({
    super.key,
    required this.colorA,
    required this.colorB,
    required this.size,
    this.animate = true,
  });

  final Color colorA;
  final Color colorB;
  final double size;

  /// False freezes the animation (it then costs nothing).
  final bool animate;

  @override
  State<GenshinSigil> createState() => _GenshinSigilState();
}

class _GenshinSigilState extends State<GenshinSigil> with SingleTickerProviderStateMixin {
  late final AnimationController _controller = AnimationController(
    vsync: this,
    duration: const Duration(seconds: 9),
  );

  @override
  void initState() {
    super.initState();
    if (widget.animate) _controller.repeat();
  }

  @override
  void didUpdateWidget(GenshinSigil oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (widget.animate && !_controller.isAnimating) {
      _controller.repeat();
    } else if (!widget.animate && _controller.isAnimating) {
      _controller.stop();
    }
  }

  @override
  void dispose() {
    _controller.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return RepaintBoundary(
      child: CustomPaint(
        size: Size.square(widget.size),
        painter: _SigilPainter(
          time: _controller,
          a: widget.colorA,
          b: widget.colorB,
          lite: widget.size < 96,
        ),
      ),
    );
  }
}

class _SigilPainter extends CustomPainter {
  _SigilPainter({
    required this.time,
    required this.a,
    required this.b,
    required this.lite,
  }) : super(repaint: time);

  final Animation<double> time;
  final Color a;
  final Color b;
  final bool lite;

  static const double _tau = 2 * math.pi;

  /// Concave four-point star centred on [c] with outer radius [r].
  static Path _star(Offset c, double r, {double pinch = 0.16}) {
    final k = r * pinch;
    return Path()
      ..moveTo(c.dx, c.dy - r)
      ..quadraticBezierTo(c.dx + k, c.dy - k, c.dx + r, c.dy)
      ..quadraticBezierTo(c.dx + k, c.dy + k, c.dx, c.dy + r)
      ..quadraticBezierTo(c.dx - k, c.dy + k, c.dx - r, c.dy)
      ..quadraticBezierTo(c.dx - k, c.dy - k, c.dx, c.dy - r)
      ..close();
  }

  static Path _diamond(Offset c, double r) {
    return Path()
      ..moveTo(c.dx, c.dy - r)
      ..lineTo(c.dx + r * 0.62, c.dy)
      ..lineTo(c.dx, c.dy + r)
      ..lineTo(c.dx - r * 0.62, c.dy)
      ..close();
  }

  @override
  void paint(Canvas canvas, Size size) {
    final s = size.shortestSide;
    if (s <= 0) return;
    final t = time.value;
    final bob = math.sin(t * _tau * 3) * s * 0.03;
    final center = Offset(size.width / 2, size.height / 2 + bob);
    final soft = Color.lerp(a, Colors.white, 0.55) ?? a;
    final softB = Color.lerp(b, Colors.white, 0.55) ?? b;

    // Glow (a radial gradient: far cheaper than a blur filter).
    final glowRadius = s * 0.5;
    canvas.drawCircle(
      center,
      glowRadius,
      Paint()
        ..shader = RadialGradient(
          colors: <Color>[a.withValues(alpha: 0.46), b.withValues(alpha: 0.16), const Color(0x00000000)],
          stops: const <double>[0.0, 0.55, 1.0],
        ).createShader(Rect.fromCircle(center: center, radius: glowRadius)),
    );

    if (!lite) {
      final ringRadius = s * 0.385;
      final spin = t * _tau;
      final ringRect = Rect.fromCircle(center: center, radius: ringRadius);

      // Outer ring with a travelling colour sweep.
      canvas.drawCircle(
        center,
        ringRadius,
        Paint()
          ..style = PaintingStyle.stroke
          ..strokeWidth = math.max(1.0, s * 0.011)
          ..shader = SweepGradient(
            colors: <Color>[a.withValues(alpha: 0.9), b.withValues(alpha: 0.25), a.withValues(alpha: 0.9)],
            transform: GradientRotation(spin),
          ).createShader(ringRect),
      );

      // Four studs riding the ring.
      final stud = Paint()..color = soft.withValues(alpha: 0.95);
      for (var i = 0; i < 4; i++) {
        final angle = spin + i * math.pi / 2;
        final p = center + Offset(math.cos(angle), math.sin(angle)) * ringRadius;
        canvas.drawPath(_diamond(p, s * 0.034), stud);
      }

      // Inner tick ring turning the other way.
      final tick = Paint()
        ..style = PaintingStyle.stroke
        ..strokeCap = StrokeCap.round
        ..strokeWidth = math.max(0.8, s * 0.007)
        ..color = softB.withValues(alpha: 0.55);
      final tickOuter = s * 0.335;
      final tickInner = s * 0.305;
      for (var i = 0; i < 16; i++) {
        final angle = -spin + i * _tau / 16;
        final dir = Offset(math.cos(angle), math.sin(angle));
        canvas.drawLine(center + dir * tickInner, center + dir * tickOuter, tick);
      }
    }

    // The star.
    final pulse = 1.0 + 0.045 * math.sin(t * _tau * 3 + 1.0);
    final starRadius = s * (lite ? 0.34 : 0.255) * pulse;
    final star = _star(center, starRadius);
    final starRect = Rect.fromCircle(center: center, radius: starRadius);
    canvas.drawPath(
      star,
      Paint()
        ..shader = LinearGradient(
          begin: Alignment.topLeft,
          end: Alignment.bottomRight,
          colors: <Color>[soft, a, b],
          stops: const <double>[0.0, 0.5, 1.0],
        ).createShader(starRect),
    );
    // Bright inner star + gem.
    canvas.drawPath(_star(center, starRadius * 0.52, pinch: 0.2), Paint()..color = Colors.white.withValues(alpha: 0.6));
    canvas.drawCircle(center, math.max(1.2, starRadius * 0.1), Paint()..color = Colors.white);

    // Drifting sparkles.
    final count = lite ? 4 : 14;
    final sparkle = Paint();
    for (var i = 0; i < count; i++) {
      final seed = (i * 0.6180339887) % 1.0;
      final speed = 1 + (i % 2);
      final phase = (t * speed + i / count) % 1.0;
      final x = center.dx + (seed - 0.5) * s * 0.78 + math.sin((phase * 2 + seed) * _tau) * s * 0.035;
      final y = size.height * 0.5 + s * 0.42 - phase * s * 0.86;
      final fade = math.sin(phase * math.pi);
      final radius = s * (0.011 + 0.012 * (((i * 7) % 5) / 4.0));
      sparkle.color = (i.isEven ? soft : softB).withValues(alpha: (fade * 0.9).clamp(0.0, 1.0).toDouble());
      if (i % 3 == 0) {
        canvas.drawPath(_star(Offset(x, y), radius * 2.6, pinch: 0.2), sparkle);
      } else {
        canvas.drawCircle(Offset(x, y), radius, sparkle);
      }
    }
  }

  @override
  bool shouldRepaint(_SigilPainter old) => old.a != a || old.b != b || old.lite != lite;
}
