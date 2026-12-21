#ifndef COMPUTATIONAL_GEOMETRY_EDGE_POLYGON_H_
#define COMPUTATIONAL_GEOMETRY_EDGE_POLYGON_H_

#include "computational_geometry/point_circle.h"

namespace computational_geometry {

struct Interval {
  int start;
  int end;

  Interval(int s, int e) : start(std::min(s, e)), end(std::max(s, e)) {}

  bool Intersects(const Interval& other) const { return !(end < other.start || other.end < start); }

  bool Contains(int val) const { return start <= val && val <= end; }

  int Length() const { return end - start; }
};

inline Position PointLinePosition(const Point& start, const Point& end, const Point& c) {
  const double cross_product = (end - start).Cross(c - start);
  const int sign = CompareDouble(cross_product);
  if (sign > 0) {
    return kLeft;
  }
  if (sign < 0) {
    return kRight;
  }
  return kCollinear;
}

class Segment {
 private:
  Point start_;
  Point end_;

 public:
  Segment(const Point& s, const Point& e) : start_(s), end_(e) {}

  bool Contains(const Point& point) const {
    if (!Collinear(start_, end_, point)) {
      return false;
    }

    const double dx = end_.X() - start_.X();
    const double dy = end_.Y() - start_.Y();

    if (IsZero(dx)) {
      return IsZero(point.X() - start_.X()) && point.Y() >= std::min(start_.Y(), end_.Y()) &&
             point.Y() <= std::max(start_.Y(), end_.Y());
    }
    if (IsZero(dy)) {
      return IsZero(point.Y() - start_.Y()) && point.X() >= std::min(start_.X(), end_.X()) &&
             point.X() <= std::max(start_.X(), end_.X());
    }

    const double t = (point.X() - start_.X()) / dx;
    return t >= 0.0 && t <= 1.0 && IsZero(point.Y() - (start_.Y() + t * dy));
  }

  double Length() const { return (end_ - start_).Length(); }

  double LengthSquared() const { return (end_ - start_).LengthSquared(); }

  const Point& Start() const { return start_; }
  const Point& End() const { return end_; }

  Point MidPoint() const { return (start_ + end_) * 0.5; }

  double DistanceToLine(const Point& point) const {
    const double area = std::abs((point - start_).Cross(end_ - start_));
    const double len = Length();
    if (IsZero(len)) {
      throw GeometryException("Segment has zero length");
    }
    return area / len;
  }

  double DistanceToPoint(const Point& point) const {
    const Point vec_se = end_ - start_;
    const Point vec_sp = point - start_;
    const Point vec_ep = point - end_;

    const double dot_se_sp = vec_se.Dot(vec_sp);
    const double dot_se_ep = vec_se.Dot(vec_ep);

    if (dot_se_sp <= 0) {
      return vec_sp.Length();
    }
    if (dot_se_ep >= 0) {
      return vec_ep.Length();
    }

    return DistanceToLine(point);
  }

  bool Intersects(const Segment& other) const {
    const double eps = config::kEpsilon;
    if (std::max(start_.X(), end_.X()) + eps < std::min(other.start_.X(), other.end_.X()) ||
        std::max(other.start_.X(), other.end_.X()) + eps < std::min(start_.X(), end_.X()) ||
        std::max(start_.Y(), end_.Y()) + eps < std::min(other.start_.Y(), other.end_.Y()) ||
        std::max(other.start_.Y(), other.end_.Y()) + eps < std::min(start_.Y(), end_.Y())) {
      return false;
    }

    const Position o1 = PointLinePosition(start_, end_, other.start_);
    const Position o2 = PointLinePosition(start_, end_, other.end_);
    const Position o3 = PointLinePosition(other.start_, other.end_, start_);
    const Position o4 = PointLinePosition(other.start_, other.end_, end_);

    if (o1 != o2 && o3 != o4) {
      return true;
    }
    if (o1 == kCollinear && Contains(other.start_)) {
      return true;
    }
    if (o2 == kCollinear && Contains(other.end_)) {
      return true;
    }
    if (o3 == kCollinear && other.Contains(start_)) {
      return true;
    }
    if (o4 == kCollinear && other.Contains(end_)) {
      return true;
    }
    return false;
  }
};

inline std::vector<Point> ConvexHull(std::vector<Point>& points) {
  if (points.size() < 3) {
    return points;
  }
  std::sort(points.begin(), points.end());

  std::vector<Point> hull;
  hull.reserve(points.size());
  for (const auto& point : points) {
    while (hull.size() >= 2) {
      const Position pos = PointLinePosition(hull[hull.size() - 2], hull[hull.size() - 1], point);
      if (pos != kRight) {
        hull.pop_back();
      } else {
        break;
      }
    }
    hull.push_back(point);
  }

  const size_t upper_size = hull.size();
  for (auto it = points.rbegin() + 1; it != points.rend(); ++it) {
    while (hull.size() > upper_size) {
      const Position pos = PointLinePosition(hull[hull.size() - 2], hull[hull.size() - 1], *it);
      if (pos != kRight) {
        hull.pop_back();
      } else {
        break;
      }
    }
    hull.push_back(*it);
  }

  if (!hull.empty()) {
    hull.pop_back();
  }
  return hull;
}

inline double SignedArea(const std::vector<Point>& polygon) {
  const size_t n = polygon.size();
  if (n < 3) {
    return 0.0;
  }

  double area = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const size_t j = (i + 1) % n;
    area += polygon[i].Cross(polygon[j]);
  }
  return area * 0.5;
}

inline double Area(const std::vector<Point>& polygon) { return std::abs(SignedArea(polygon)); }

class Polygon {
 private:
  std::vector<Point> vertices_;
  double area_ = 0.0;

 public:
  explicit Polygon(const std::vector<Point>& points) : vertices_(points) {
    if (vertices_.size() >= 3) {
      const double signed_area = SignedArea(vertices_);
      if (signed_area < 0) {
        std::reverse(vertices_.begin(), vertices_.end());
      }
      area_ = std::abs(signed_area);
    }
  }

  bool IsValid() const { return vertices_.size() >= 3; }
  size_t VertexCount() const { return vertices_.size(); }
  const std::vector<Point>& Vertices() const { return vertices_; }

  double Area() const { return area_; }

  double Perimeter() const {
    if (vertices_.size() < 2) {
      return 0.0;
    }
    double perimeter = 0.0;
    for (size_t i = 0; i < vertices_.size(); ++i) {
      const size_t next = (i + 1) % vertices_.size();
      perimeter += vertices_[i].DistanceTo(vertices_[next]);
    }
    return perimeter;
  }

  bool Contains(const Point& point) const {
    if (vertices_.size() < 3) {
      return false;
    }

    for (size_t i = 0; i < vertices_.size(); ++i) {
      const size_t next = (i + 1) % vertices_.size();
      if (Segment(vertices_[i], vertices_[next]).Contains(point)) {
        return true;
      }
    }

    bool inside = false;
    for (size_t i = 0, j = vertices_.size() - 1; i < vertices_.size(); j = i++) {
      const Point& pi = vertices_[i];
      const Point& pj = vertices_[j];
      const bool intersects =
          ((pi.Y() > point.Y()) != (pj.Y() > point.Y())) &&
          (point.X() < (pj.X() - pi.X()) * (point.Y() - pi.Y()) / (pj.Y() - pi.Y()) + pi.X());
      if (intersects) {
        inside = !inside;
      }
    }
    return inside;
  }
};

}  // namespace computational_geometry

#endif  // COMPUTATIONAL_GEOMETRY_EDGE_POLYGON_H_
