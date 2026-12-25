#include "macro/core/ai/NavMesh.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "DetourNavMesh.h"
#include "DetourNavMeshBuilder.h"
#include "DetourNavMeshQuery.h"
#include "Recast.h"

namespace macro::ai {

namespace {
constexpr unsigned short kWalkFlag = 1;
constexpr int kMaxPolys = 512;
void Put(float* d, Vec3 v) { d[0] = v.x, d[1] = v.y, d[2] = v.z; }
Vec3 Get(const float* s) { return {s[0], s[1], s[2]}; }
struct RecastFree { // owners for Recast's intermediate data (freed whatever path Build takes)
    rcHeightfield* hf = nullptr;
    rcCompactHeightfield* chf = nullptr;
    rcContourSet* cset = nullptr;
    rcPolyMesh* pmesh = nullptr;
    rcPolyMeshDetail* dmesh = nullptr;
    ~RecastFree() { rcFreeHeightField(hf), rcFreeCompactHeightfield(chf), rcFreeContourSet(cset), rcFreePolyMesh(pmesh), rcFreePolyMeshDetail(dmesh); }
};
} // namespace

struct NavMeshNavigation::Impl {
    dtNavMesh* mesh = nullptr;
    dtNavMeshQuery* query = nullptr;
    dtQueryFilter filter;
    float extents[3] = {2.0f, 4.0f, 2.0f}; ///< search box half size for snapping points onto the mesh
    ~Impl() { dtFreeNavMeshQuery(query), dtFreeNavMesh(mesh); }
    dtPolyRef Nearest(Vec3 p, float* onMesh, const float* ext = nullptr) const {
        float c[3];
        Put(c, p);
        dtPolyRef ref = 0;
        if (dtStatusFailed(query->findNearestPoly(c, ext ? ext : extents, &filter, &ref, onMesh))) { return 0; }
        return ref;
    }
};

NavMeshNavigation::NavMeshNavigation() : m_impl(std::make_unique<Impl>()) {}
NavMeshNavigation::~NavMeshNavigation() = default;

std::unique_ptr<NavMeshNavigation> NavMeshNavigation::Build(std::span<const Vec3> vertices, std::span<const std::uint32_t> indices,
                                                            const NavMeshSettings& s, std::string* error) {
    auto fail = [&](const char* why) -> std::unique_ptr<NavMeshNavigation> { if (error) { *error = why; } return nullptr; };
    if (vertices.empty() || indices.size() < 3) { return fail("no triangles"); }
    const int nverts = int(vertices.size()), ntris = int(indices.size() / 3);
    for (std::uint32_t i : indices) { if (i >= vertices.size()) { return fail("index out of range"); } }
    std::vector<float> verts(vertices.size() * 3);
    for (std::size_t i = 0; i < vertices.size(); ++i) { Put(&verts[i * 3], vertices[i]); }
    std::vector<int> tris(indices.begin(), indices.begin() + std::ptrdiff_t(ntris) * 3);

    rcConfig cfg{};
    cfg.cs = s.cellSize, cfg.ch = s.cellHeight;
    cfg.walkableSlopeAngle = s.agentMaxSlope;
    cfg.walkableHeight = int(std::ceil(s.agentHeight / cfg.ch));
    cfg.walkableClimb = int(std::floor(s.agentMaxClimb / cfg.ch));
    cfg.walkableRadius = int(std::ceil(s.agentRadius / cfg.cs));
    cfg.maxEdgeLen = int(s.edgeMaxLength / cfg.cs);
    cfg.maxSimplificationError = s.edgeMaxError;
    cfg.minRegionArea = int(s.regionMinSize * s.regionMinSize);
    cfg.mergeRegionArea = int(s.regionMergeSize * s.regionMergeSize);
    cfg.maxVertsPerPoly = 6;
    cfg.detailSampleDist = s.detailSampleDistance < 0.9f ? 0.0f : cfg.cs * s.detailSampleDistance;
    cfg.detailSampleMaxError = cfg.ch * s.detailSampleMaxError;
    rcCalcBounds(verts.data(), nverts, cfg.bmin, cfg.bmax);
    rcCalcGridSize(cfg.bmin, cfg.bmax, cfg.cs, &cfg.width, &cfg.height);
    if (std::int64_t(cfg.width) * cfg.height > 64ll * 1024 * 1024) { return fail("level too large for one tile at this cell size"); }

    rcContext ctx(false);
    RecastFree r;
    r.hf = rcAllocHeightfield();
    if (!r.hf || !rcCreateHeightfield(&ctx, *r.hf, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch)) { return fail("heightfield"); }
    std::vector<unsigned char> areas(std::size_t(ntris), 0);
    rcMarkWalkableTriangles(&ctx, cfg.walkableSlopeAngle, verts.data(), nverts, tris.data(), ntris, areas.data());
    if (!rcRasterizeTriangles(&ctx, verts.data(), nverts, tris.data(), areas.data(), ntris, *r.hf, cfg.walkableClimb)) { return fail("rasterise"); }
    rcFilterLowHangingWalkableObstacles(&ctx, cfg.walkableClimb, *r.hf);
    rcFilterLedgeSpans(&ctx, cfg.walkableHeight, cfg.walkableClimb, *r.hf);
    rcFilterWalkableLowHeightSpans(&ctx, cfg.walkableHeight, *r.hf);
    r.chf = rcAllocCompactHeightfield();
    if (!r.chf || !rcBuildCompactHeightfield(&ctx, cfg.walkableHeight, cfg.walkableClimb, *r.hf, *r.chf)) { return fail("compact heightfield"); }
    if (!rcErodeWalkableArea(&ctx, cfg.walkableRadius, *r.chf)) { return fail("erode"); }
    if (!rcBuildDistanceField(&ctx, *r.chf) || !rcBuildRegions(&ctx, *r.chf, 0, cfg.minRegionArea, cfg.mergeRegionArea)) { return fail("regions"); }
    r.cset = rcAllocContourSet();
    if (!r.cset || !rcBuildContours(&ctx, *r.chf, cfg.maxSimplificationError, cfg.maxEdgeLen, *r.cset)) { return fail("contours"); }
    r.pmesh = rcAllocPolyMesh();
    if (!r.pmesh || !rcBuildPolyMesh(&ctx, *r.cset, cfg.maxVertsPerPoly, *r.pmesh)) { return fail("polygons"); }
    r.dmesh = rcAllocPolyMeshDetail();
    if (!r.dmesh || !rcBuildPolyMeshDetail(&ctx, *r.pmesh, *r.chf, cfg.detailSampleDist, cfg.detailSampleMaxError, *r.dmesh)) { return fail("detail mesh"); }
    if (r.pmesh->npolys == 0) { return fail("nothing walkable"); }
    for (int i = 0; i < r.pmesh->npolys; ++i) {
        if (r.pmesh->areas[i] == RC_WALKABLE_AREA) { r.pmesh->flags[i] = kWalkFlag; }
    }

    dtNavMeshCreateParams p{};
    p.verts = r.pmesh->verts, p.vertCount = r.pmesh->nverts;
    p.polys = r.pmesh->polys, p.polyAreas = r.pmesh->areas, p.polyFlags = r.pmesh->flags, p.polyCount = r.pmesh->npolys, p.nvp = r.pmesh->nvp;
    p.detailMeshes = r.dmesh->meshes, p.detailVerts = r.dmesh->verts, p.detailVertsCount = r.dmesh->nverts;
    p.detailTris = r.dmesh->tris, p.detailTriCount = r.dmesh->ntris;
    p.walkableHeight = s.agentHeight, p.walkableRadius = s.agentRadius, p.walkableClimb = s.agentMaxClimb;
    std::memcpy(p.bmin, r.pmesh->bmin, sizeof(p.bmin)), std::memcpy(p.bmax, r.pmesh->bmax, sizeof(p.bmax));
    p.cs = cfg.cs, p.ch = cfg.ch, p.buildBvTree = true;
    unsigned char* data = nullptr;
    int size = 0;
    if (!dtCreateNavMeshData(&p, &data, &size)) { return fail("navmesh data (too many vertices for one tile?)"); }

    std::unique_ptr<NavMeshNavigation> nav(new NavMeshNavigation());
    Impl& m = *nav->m_impl;
    m.mesh = dtAllocNavMesh();
    if (!m.mesh || dtStatusFailed(m.mesh->init(data, size, DT_TILE_FREE_DATA))) { dtFree(data); return fail("navmesh init"); }
    m.query = dtAllocNavMeshQuery();
    if (!m.query || dtStatusFailed(m.query->init(m.mesh, std::max(s.maxSearchNodes, 64)))) { return fail("query init"); }
    m.filter.setIncludeFlags(kWalkFlag);
    m.extents[0] = m.extents[2] = std::max(2.0f, s.agentRadius * 4.0f), m.extents[1] = std::max(4.0f, s.agentHeight * 2.0f);
    return nav;
}

bool NavMeshNavigation::FindPath(Vec3 start, Vec3 goal, std::vector<Vec3>& out, bool partial) {
    out.clear();
    Impl& m = *m_impl;
    float s[3], g[3];
    const dtPolyRef a = m.Nearest(start, s), b = m.Nearest(goal, g);
    if (!a || !b) { return false; }
    dtPolyRef polys[kMaxPolys];
    int n = 0;
    const dtStatus st = m.query->findPath(a, b, s, g, &m.filter, polys, &n, kMaxPolys);
    if (dtStatusFailed(st) || n == 0) { return false; }
    const bool reached = polys[n - 1] == b && !dtStatusDetail(st, DT_OUT_OF_NODES);
    if (!reached && !partial) { return false; }
    float end[3];
    std::memcpy(end, g, sizeof(end));
    if (!reached) { m.query->closestPointOnPoly(polys[n - 1], g, end, nullptr); } // as close as the agent can get
    float corners[kMaxPolys * 3];
    int count = 0;
    if (dtStatusFailed(m.query->findStraightPath(s, end, polys, n, corners, nullptr, nullptr, &count, kMaxPolys))) { return false; }
    out.reserve(std::size_t(count));
    for (int i = 0; i < count; ++i) { out.push_back(Get(&corners[i * 3])); }
    return reached;
}

bool NavMeshNavigation::Walkable(Vec3 position) const {
    const float tight[3] = {0.05f, 0.5f, 0.05f}; // on the mesh: directly over a polygon, within half a metre vertically
    float on[3];
    const dtPolyRef ref = m_impl->Nearest(position, on, tight);
    return ref && std::abs(on[0] - position.x) < 1e-3f && std::abs(on[2] - position.z) < 1e-3f;
}

std::optional<Vec3> NavMeshNavigation::NearestWalkable(Vec3 position, float radius) const {
    const float ext[3] = {radius, std::max(radius, 1.0f), radius};
    float on[3];
    if (!m_impl->Nearest(position, on, ext)) { return std::nullopt; }
    const Vec3 p = Get(on);
    if ((p - position).Length() > radius * 1.7321f) { return std::nullopt; }
    return p;
}

bool NavMeshNavigation::StraightWalk(Vec3 a, Vec3 b) const {
    // Detour's raycast from a point exactly on a polygon vertex (path corners are) can start in a polygon the line
    // leaves at once through a wall edge; so the line counts as clear when the cast reaches in either direction.
    const Impl& m = *m_impl;
    auto cast = [&](Vec3 from, Vec3 to) {
        float s[3], e[3];
        Put(e, to);
        const dtPolyRef ref = m.Nearest(from, s);
        if (!ref) { return false; }
        float t = 0.0f, normal[3];
        dtPolyRef hit[64];
        int n = 0;
        if (dtStatusFailed(m.query->raycast(ref, s, e, &m.filter, &t, normal, hit, &n, 64))) { return false; }
        return t >= 0.99f; // FLT_MAX when nothing was hit (a graze at the very end is clear)
    };
    return cast(a, b) || cast(b, a);
}

int NavMeshNavigation::PolygonCount() const {
    const dtNavMesh* mesh = m_impl->mesh;
    int count = 0;
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* tile = mesh->getTile(i);
        if (tile && tile->header) { count += tile->header->polyCount; }
    }
    return count;
}

void NavMeshNavigation::DebugTriangles(std::vector<Vec3>& out) const {
    out.clear();
    const dtNavMesh* mesh = m_impl->mesh;
    for (int t = 0; t < mesh->getMaxTiles(); ++t) {
        const dtMeshTile* tile = mesh->getTile(t);
        if (!tile || !tile->header) { continue; }
        for (int i = 0; i < tile->header->polyCount; ++i) {
            const dtPoly& poly = tile->polys[i];
            if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) { continue; }
            const dtPolyDetail& pd = tile->detailMeshes[i];
            for (int j = 0; j < pd.triCount; ++j) {
                const unsigned char* tri = &tile->detailTris[(pd.triBase + unsigned(j)) * 4];
                for (int k = 0; k < 3; ++k) {
                    const float* v = tri[k] < poly.vertCount ? &tile->verts[poly.verts[tri[k]] * 3] : &tile->detailVerts[(pd.vertBase + tri[k] - poly.vertCount) * 3];
                    out.push_back(Get(v));
                }
            }
        }
    }
}

} // namespace macro::ai
