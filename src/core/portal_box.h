#pragma once

// Visibility of a portal box (a doorway: center and half sizes) against view planes whose inside is n.p > d (F5.8).
namespace core::portal_box {

struct Box {
  float center[3];
  float half[3];
};

// The engine's own test: out only when all 8 corners are outside the same plane.
inline bool visible(const Box& b, const float (*planes)[4], int count) {
  for (int i = 0; i < count; ++i) {
    const float* p = planes[i];
    bool in = false;
    for (int c = 0; c < 8 && !in; ++c) {
      float s = -p[3];
      for (int k = 0; k < 3; ++k) s += p[k] * (b.center[k] + ((c >> k) & 1 ? b.half[k] : -b.half[k]));
      in = s > 0.0f;
    }
    if (!in) return false;
  }
  return true;
}

// The box grown on every side. A camera standing in the doorway has the whole box nearer than the near plane, so the
// test above calls it out of view; grown by more than the near distance it is in view again.
inline Box grown(const Box& b, float margin) {
  Box g = b;
  for (float& h : g.half) h += margin;
  return g;
}

}  // namespace core::portal_box
