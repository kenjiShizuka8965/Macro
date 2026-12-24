// MTSDF generation (see Msdf.hpp). Follows msdfgen's approach: corner detection and edge colouring per contour,
// per-channel nearest edge with pseudo-distances past the ends, true distance with the sign from the non-zero winding
// rule in alpha, and a correction pass where the channels' median disagrees with the true inside / outside.
#include "macro/core/text/Msdf.hpp"
#include <algorithm>
#include <cmath>

namespace macro::text {

namespace {

struct V { double x, y; };
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y}; }
V operator*(V a, double s) { return {a.x * s, a.y * s}; }
double Dot(V a, V b) { return a.x * b.x + a.y * b.y; }
double Cross(V a, V b) { return a.x * b.y - a.y * b.x; }
double Len(V a) { return std::sqrt(Dot(a, a)); }
V Norm(V a) { const double l = Len(a); return l > 0 ? a * (1.0 / l) : V{0, 1}; }

enum : std::uint8_t { RED = 1, GREEN = 2, BLUE = 4, YELLOW = RED | GREEN, MAGENTA = RED | BLUE, CYAN = GREEN | BLUE, WHITE = 7 };

struct Edge {
    int kind; // 1 line, 2 quadratic
    V p0, p1, p2;
    std::uint8_t color = WHITE;
    V Point(double t) const {
        if (kind == 1) { return p0 + (p1 - p0) * t; }
        const double u = 1 - t;
        return p0 * (u * u) + p1 * (2 * u * t) + p2 * (t * t);
    }
    V Dir(double t) const {
        if (kind == 1) { return p1 - p0; }
        V d = (p1 - p0) * (2 * (1 - t)) + (p2 - p1) * (2 * t);
        if (d.x == 0 && d.y == 0) { d = p2 - p0; } // degenerate control point
        return d;
    }
    V End() const { return kind == 1 ? p1 : p2; }
};

struct Dist {
    double d = 1e30;     // signed
    double dot = 1;      // tie-break: |cos| between the edge direction and the direction to the point (smaller wins)
    double t = 0;        // parameter of the nearest point (< 0 / > 1: beyond an end, where pseudo-distance applies)
    const Edge* edge = nullptr;
    bool Better(const Dist& o) const {
        const double a = std::abs(d), b = std::abs(o.d);
        return a < b - 1e-9 || (std::abs(a - b) <= 1e-9 && dot < o.dot);
    }
};

int SolveQuadratic(double x[2], double a, double b, double c) {
    if (std::abs(a) < 1e-14) {
        if (std::abs(b) < 1e-14) { return 0; }
        x[0] = -c / b;
        return 1;
    }
    double disc = b * b - 4 * a * c;
    if (disc > 0) { disc = std::sqrt(disc); x[0] = (-b + disc) / (2 * a), x[1] = (-b - disc) / (2 * a); return 2; }
    if (disc == 0) { x[0] = -b / (2 * a); return 1; }
    return 0;
}
int SolveCubicNormed(double x[3], double a, double b, double c) {
    const double a2 = a * a;
    double q = (a2 - 3 * b) / 9, r = (a * (2 * a2 - 9 * b) + 27 * c) / 54;
    const double r2 = r * r, q3 = q * q * q;
    a /= 3;
    if (r2 < q3) {
        double t = r / std::sqrt(q3);
        t = std::clamp(t, -1.0, 1.0);
        t = std::acos(t);
        q = -2 * std::sqrt(q);
        x[0] = q * std::cos(t / 3) - a;
        x[1] = q * std::cos((t + 2 * 3.14159265358979323846) / 3) - a;
        x[2] = q * std::cos((t - 2 * 3.14159265358979323846) / 3) - a;
        return 3;
    }
    double A = -std::cbrt(std::abs(r) + std::sqrt(r2 - q3));
    if (r < 0) { A = -A; }
    const double B = A == 0 ? 0 : q / A;
    x[0] = (A + B) - a;
    x[1] = -0.5 * (A + B) - a;
    x[2] = 0.5 * std::sqrt(3.0) * (A - B);
    return std::abs(x[2]) < 1e-14 ? 2 : 1;
}
int SolveCubic(double x[3], double a, double b, double c, double d) {
    if (std::abs(a) > 1e-14) {
        const double bn = b / a;
        if (std::abs(bn) < 1e6) { return SolveCubicNormed(x, bn, c / a, d / a); }
    }
    return SolveQuadratic(x, b, c, d);
}

Dist EdgeDistance(const Edge& e, V p) {
    Dist out;
    out.edge = &e;
    if (e.kind == 1) {
        const V ab = e.p1 - e.p0, ap = p - e.p0;
        const double len2 = Dot(ab, ab);
        const double t = len2 > 0 ? Dot(ap, ab) / len2 : 0;
        const V q = t <= 0 ? e.p0 : t >= 1 ? e.p1 : e.Point(t);
        const V qp = p - q;
        const double dist = Len(qp);
        out.d = Cross(ab, qp) >= 0 ? dist : -dist;
        out.dot = dist > 0 ? std::abs(Dot(Norm(ab), qp * (1.0 / dist))) : 0;
        out.t = t;
        if (t > 0 && t < 1) { out.dot = 0; }
        return out;
    }
    // quadratic: roots of d/dt |B(t) - p|^2
    const V qa = e.p0 - p, ab = e.p1 - e.p0, br = e.p2 - e.p1 - ab;
    const double a = Dot(br, br), b = 3 * Dot(ab, br), c = 2 * Dot(ab, ab) + Dot(qa, br), d = Dot(qa, ab);
    double roots[3];
    const int n = SolveCubic(roots, a, b, c, d);
    // endpoints first
    auto consider = [&](double t, V q, bool interior) {
        const V qp = p - q;
        const double dist = Len(qp);
        const V dir = e.Dir(t);
        Dist cand;
        cand.edge = &e;
        cand.d = Cross(dir, qp) >= 0 ? dist : -dist;
        cand.dot = interior || dist == 0 ? 0 : std::abs(Dot(Norm(dir), qp * (1.0 / dist)));
        cand.t = t;
        if (!interior) { // beyond an end: mark it so pseudo-distance can extend the tangent there
            if (t == 0 && Dot(qp, Norm(e.Dir(0))) < 0) { cand.t = -1; }
            if (t == 1 && Dot(qp, Norm(e.Dir(1))) > 0) { cand.t = 2; }
        }
        if (cand.Better(out)) { out = cand; }
    };
    out.d = 1e30;
    consider(0, e.p0, false);
    consider(1, e.p2, false);
    for (int i = 0; i < n; ++i) {
        if (roots[i] > 0 && roots[i] < 1) { consider(roots[i], e.Point(roots[i]), true); }
    }
    return out;
}

/// Extends the nearest edge's end tangent when the nearest point is past an end (keeps corners sharp).
double PseudoDistance(const Dist& dist, V p) {
    if (!dist.edge) { return dist.d; }
    const Edge& e = *dist.edge;
    if (dist.t < 0) {
        const V dir = Norm(e.Dir(0)), aq = p - e.p0;
        if (Dot(aq, dir) < 0) {
            const double pseudo = Cross(dir, aq);
            if (std::abs(pseudo) <= std::abs(dist.d)) { return pseudo; }
        }
    } else if (dist.t > 1) {
        const V dir = Norm(e.Dir(1)), bq = p - e.End();
        if (Dot(bq, dir) > 0) {
            const double pseudo = Cross(dir, bq);
            if (std::abs(pseudo) <= std::abs(dist.d)) { return pseudo; }
        }
    }
    return dist.d;
}

int Winding(const std::vector<std::vector<Edge>>& contours, V p) {
    int w = 0;
    for (const auto& c : contours) {
        for (const Edge& e : c) {
            if (e.kind == 1) {
                const V a = e.p0, b = e.p1;
                if ((a.y <= p.y) != (b.y <= p.y)) {
                    const double x = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
                    if (x > p.x) { w += b.y > a.y ? 1 : -1; }
                }
            } else {
                // y(t) = (1-t)^2 y0 + 2(1-t)t y1 + t^2 y2 = p.y
                const double A = e.p0.y - 2 * e.p1.y + e.p2.y, B = 2 * (e.p1.y - e.p0.y), C = e.p0.y - p.y;
                double ts[2];
                const int n = SolveQuadratic(ts, A, B, C);
                for (int i = 0; i < n; ++i) {
                    const double t = ts[i];
                    if (t < 0 || t >= 1) { continue; }
                    if (e.Point(t).x <= p.x) { continue; }
                    const double dy = e.Dir(t).y;
                    if (dy != 0) { w += dy > 0 ? 1 : -1; }
                }
            }
        }
    }
    return w;
}

void ColorContour(std::vector<Edge>& edges) {
    const std::size_t m = edges.size();
    if (m == 0) { return; }
    const double sinThreshold = std::sin(3.0);
    std::vector<std::size_t> corners;
    for (std::size_t i = 0; i < m; ++i) {
        const V a = Norm(edges[(i + m - 1) % m].Dir(1)), b = Norm(edges[i].Dir(0));
        if (Dot(a, b) <= 0 || std::abs(Cross(a, b)) > sinThreshold) { corners.push_back(i); }
    }
    if (corners.empty()) { for (Edge& e : edges) { e.color = WHITE; } return; }
    if (corners.size() == 1) { // a teardrop: three colours along the contour from the corner
        const std::uint8_t colors[3] = {MAGENTA, WHITE, YELLOW};
        const std::size_t c0 = corners[0];
        for (std::size_t k = 0; k < m; ++k) {
            const int idx = m >= 3 ? int(3 + 2.875 * double(k) / double(m - 1) - 1.4375 + 0.5) - 2 : int(k);
            edges[(c0 + k) % m].color = colors[std::clamp(idx, 0, 2)];
        }
        return;
    }
    const std::uint8_t cycle[3] = {CYAN, MAGENTA, YELLOW};
    int ci = 0;
    const std::size_t start = corners[0];
    std::size_t cornerIndex = 0;
    for (std::size_t k = 0; k < m; ++k) {
        const std::size_t i = (start + k) % m;
        if (cornerIndex < corners.size() && i == corners[cornerIndex] && k > 0) { ci = (ci + 1) % 3; }
        if (cornerIndex < corners.size() && i == corners[cornerIndex]) { ++cornerIndex; }
        edges[i].color = cycle[ci];
    }
    // the last spline must differ from the first (they meet at the first corner)
    const std::size_t last = (start + m - 1) % m;
    if (edges[last].color == edges[start].color) {
        const std::uint8_t other = cycle[(ci + 1) % 3] == edges[start].color ? cycle[(ci + 2) % 3] : cycle[(ci + 1) % 3];
        for (std::size_t k = m; k-- > 0;) { // recolour the final run (back to the previous corner)
            const std::size_t i = (start + k) % m;
            if (edges[i].color != edges[last].color) { break; }
            edges[i].color = other;
            if (std::find(corners.begin(), corners.end(), i) != corners.end()) { break; }
        }
    }
}

double Median(double a, double b, double c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }

} // namespace

bool GenerateMsdf(const std::vector<PathCommand>& path, float scale, float range, MsdfGlyph& out) {
    out = {};
    // outline -> contours of lines and quadratics (cubics split into 4 quadratics each), font units
    std::vector<std::vector<Edge>> contours;
    V cur{0, 0}, start{0, 0};
    auto addEdge = [&](Edge e) {
        if (contours.empty()) { contours.emplace_back(); }
        if (Len(e.End() - e.p0) < 1e-9 && (e.kind == 1 || Len(e.p1 - e.p0) < 1e-9)) { return; }
        contours.back().push_back(e);
    };
    auto close = [&] {
        if (!contours.empty() && !contours.back().empty() && Len(cur - start) > 1e-9) { addEdge({1, cur, start, {}}); }
    };
    for (const PathCommand& c : path) {
        const V p{c.x, c.y};
        switch (c.kind) {
        case PathCommand::Move: close(); contours.emplace_back(); cur = start = p; break;
        case PathCommand::Line: addEdge({1, cur, p, {}}); cur = p; break;
        case PathCommand::Quad: addEdge({2, cur, V{c.x1, c.y1}, p}); cur = p; break;
        case PathCommand::Cubic: {
            const V p0 = cur, p1{c.x1, c.y1}, p2{c.x2, c.y2}, p3 = p;
            auto at = [&](double t) { const double u = 1 - t; return p0 * (u * u * u) + p1 * (3 * u * u * t) + p2 * (3 * u * t * t) + p3 * (t * t * t); };
            auto deriv = [&](double t) { const double u = 1 - t; return (p1 - p0) * (3 * u * u) + (p2 - p1) * (6 * u * t) + (p3 - p2) * (3 * t * t); };
            constexpr int kPieces = 4;
            for (int k = 0; k < kPieces; ++k) {
                const double t0 = double(k) / kPieces, t1 = double(k + 1) / kPieces;
                const V a = at(t0), b = at(t1), da = deriv(t0) * (t1 - t0), db = deriv(t1) * (t1 - t0);
                // control point: where the end tangents meet (midpoint of the two estimates)
                const V ctrl = ((a + da * 0.5) + (b - db * 0.5)) * 0.5;
                addEdge({2, a, ctrl, b});
            }
            cur = p;
            break;
        }
        }
    }
    close();
    contours.erase(std::remove_if(contours.begin(), contours.end(), [](const std::vector<Edge>& c) { return c.empty(); }), contours.end());
    if (contours.empty()) { return false; }
    // bounds (control points: a slight overestimate is fine) -> bitmap
    double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
    for (const auto& c : contours) {
        for (const Edge& e : c) {
            const int n = e.kind == 1 ? 2 : 3;
            const V pts[3] = {e.p0, e.p1, e.p2};
            for (int k = 0; k < n; ++k) {
                x0 = std::min(x0, pts[k].x), y0 = std::min(y0, pts[k].y), x1 = std::max(x1, pts[k].x), y1 = std::max(y1, pts[k].y);
            }
        }
    }
    const int width = int(std::ceil((x1 - x0) * scale + 2 * range)), height = int(std::ceil((y1 - y0) * scale + 2 * range));
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) { return false; }
    // to pixel space (y up, origin at the bitmap's bottom-left)
    const double ox = range - x0 * scale, oy = range - y0 * scale;
    for (auto& c : contours) {
        for (Edge& e : c) {
            for (V* q : {&e.p0, &e.p1, &e.p2}) { q->x = q->x * scale + ox, q->y = q->y * scale + oy; }
        }
    }
    // orientation: the largest contour is outside; distances are positive inside
    double bestArea = 0;
    for (const auto& c : contours) {
        double area = 0;
        for (const Edge& e : c) {
            area += Cross(e.p0, e.p1);
            if (e.kind == 2) { area += Cross(e.p1, e.p2); } // (control polygon: enough for the sign)
        }
        if (std::abs(area) > std::abs(bestArea)) { bestArea = area; }
    }
    const double orient = bestArea >= 0 ? 1.0 : -1.0; // counter-clockwise outer contour: inside is on the left
    for (auto& c : contours) { ColorContour(c); }
    out.width = width, out.height = height;
    out.originX = float(ox);
    out.originY = float(double(height) - oy);
    out.pixels.assign(std::size_t(width) * std::size_t(height) * 4, 0);
    const double toByte = 1.0 / (2.0 * range);
    std::vector<float> field(std::size_t(width) * std::size_t(height) * 4); // normalised: 0.5 = edge
    for (int row = 0; row < height; ++row) {
        for (int col = 0; col < width; ++col) {
            const V p{col + 0.5, double(height - 1 - row) + 0.5};
            Dist r, g, b, any;
            for (const auto& c : contours) {
                for (const Edge& e : c) {
                    const Dist d = EdgeDistance(e, p);
                    if (d.Better(any)) { any = d; }
                    if ((e.color & RED) && d.Better(r)) { r = d; }
                    if ((e.color & GREEN) && d.Better(g)) { g = d; }
                    if ((e.color & BLUE) && d.Better(b)) { b = d; }
                }
            }
            const bool inside = Winding(contours, p) != 0;
            const double trueDist = (inside ? 1.0 : -1.0) * std::abs(any.d);
            double dr = PseudoDistance(r, p) * orient, dg = PseudoDistance(g, p) * orient, db = PseudoDistance(b, p) * orient;
            if (!r.edge) { dr = trueDist; }
            if (!g.edge) { dg = trueDist; }
            if (!b.edge) { db = trueDist; }
            const double med = Median(dr, dg, db);
            if ((med > 0) != inside || std::abs(med - trueDist) > range) { dr = dg = db = trueDist; } // correction
            float* px = &field[(std::size_t(row) * std::size_t(width) + std::size_t(col)) * 4];
            px[0] = float(0.5 + dr * toByte), px[1] = float(0.5 + dg * toByte), px[2] = float(0.5 + db * toByte), px[3] = float(0.5 + trueDist * toByte);
        }
    }
    // clash correction (msdfgen's): neighbouring texels whose channels change a lot in different directions make
    // bilinear filtering cross the edge between them: flatten the one farther from an edge to its median
    const float threshold = float(1.001 * toByte);
    auto clash = [&](const float* a, const float* b) {
        float a0 = a[0], a1 = a[1], a2 = a[2], b0 = b[0], b1 = b[1], b2 = b[2];
        if (std::abs(b0 - a0) < std::abs(b1 - a1)) { std::swap(a0, a1), std::swap(b0, b1); }
        if (std::abs(b1 - a1) < std::abs(b2 - a2)) {
            std::swap(a1, a2), std::swap(b1, b2);
            if (std::abs(b0 - a0) < std::abs(b1 - a1)) { std::swap(a0, a1), std::swap(b0, b1); }
        }
        return std::abs(b1 - a1) >= threshold && !(b0 == b1 && b0 == b2) && std::abs(a2 - 0.5f) >= std::abs(b2 - 0.5f);
    };
    std::vector<std::size_t> flagged;
    for (int row = 0; row < height; ++row) {
        for (int col = 0; col < width; ++col) {
            const std::size_t i = std::size_t(row) * std::size_t(width) + std::size_t(col);
            const float* a = &field[i * 4];
            if ((col > 0 && clash(a, a - 4)) || (col < width - 1 && clash(a, a + 4)) ||
                (row > 0 && clash(a, a - std::size_t(width) * 4)) || (row < height - 1 && clash(a, a + std::size_t(width) * 4))) {
                flagged.push_back(i);
            }
        }
    }
    for (std::size_t i : flagged) {
        float* a = &field[i * 4];
        a[0] = a[1] = a[2] = float(Median(a[0], a[1], a[2]));
    }
    for (std::size_t i = 0; i < field.size(); ++i) { out.pixels[i] = std::uint8_t(std::clamp(int(std::lround(field[i] * 255.0f)), 0, 255)); }
    return true;
}

} // namespace macro::text
