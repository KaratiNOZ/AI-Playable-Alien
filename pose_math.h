#pragma once

#include <cmath>

namespace PoseMath {
struct Q { float x, y, z, w; };
inline Q QMul(const Q& a, const Q& b) {
  return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
           a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
inline Q QConj(const Q& a) { return { -a.x, -a.y, -a.z, a.w }; }
inline Q QNorm(Q q) {
  const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  if (!(l > 1e-6f)) return { 0, 0, 0, 1 };
  return { q.x / l, q.y / l, q.z / l, q.w / l };
}
inline void QRot(const Q& q, const float v[3], float o[3]) {  // v' = q v q*
  const float tx = 2 * (q.y * v[2] - q.z * v[1]), ty = 2 * (q.z * v[0] - q.x * v[2]), tz = 2 * (q.x * v[1] - q.y * v[0]);
  o[0] = v[0] + q.w * tx + (q.y * tz - q.z * ty);
  o[1] = v[1] + q.w * ty + (q.z * tx - q.x * tz);
  o[2] = v[2] + q.w * tz + (q.x * ty - q.y * tx);
}
inline Q QNlerp(Q a, Q b, float t) {
  if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0) b = { -b.x, -b.y, -b.z, -b.w };
  return QNorm({ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t });
}
// мир модели (анимация+0x10): 4x4 «строкой» — строки 0..2 — куда идут оси X, Y, Z модели, строка 3 (+0x40) — перенос.
// В виде «столбцом» (v' = R v + t): R[r][c] = a[c*4 + r]
inline Q QFromRowMatrix(const float* a) {
  const float m00 = a[0], m01 = a[4], m02 = a[8], m10 = a[1], m11 = a[5], m12 = a[9], m20 = a[2], m21 = a[6], m22 = a[10];
  const float tr = m00 + m11 + m22;
  Q q;
  if (tr > 0) {
    const float s = std::sqrt(tr + 1.f) * 2;
    q = { (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s };
  } else if (m00 > m11 && m00 > m22) {
    const float s = std::sqrt(1.f + m00 - m11 - m22) * 2;
    q = { 0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
  } else if (m11 > m22) {
    const float s = std::sqrt(1.f + m11 - m00 - m22) * 2;
    q = { (m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s };
  } else {
    const float s = std::sqrt(1.f + m22 - m00 - m11) * 2;
    q = { (m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s };
  }
  return QNorm(q);
}
}  // namespace PoseMath
