// Standalone verification for the Visibility Buffer 2 triangle filter fixes.
// It mirrors the clip/screen-space math of TriangleFiltering.comp.fsl with a
// real reverse-Z perspective projection and checks that no triangle that
// actually covers a viewport sample is ever culled.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

struct float2 { float x, y; };
struct float4 { float x, y, z, w; };
struct float4x4 { float m[4][4]; };

static float4 mul(const float4x4& mtx, const float4& v)
{
    float4 r{};
    // Forge stores matrices row-major: row dot vector.
    r.x = mtx.m[0][0] * v.x + mtx.m[0][1] * v.y + mtx.m[0][2] * v.z + mtx.m[0][3] * v.w;
    r.y = mtx.m[1][0] * v.x + mtx.m[1][1] * v.y + mtx.m[1][2] * v.z + mtx.m[1][3] * v.w;
    r.z = mtx.m[2][0] * v.x + mtx.m[2][1] * v.y + mtx.m[2][2] * v.z + mtx.m[2][3] * v.w;
    r.w = mtx.m[3][0] * v.x + mtx.m[3][1] * v.y + mtx.m[3][2] * v.z + mtx.m[3][3] * v.w;
    return r;
}

// LH perspective, reverse-Z. Derived from Forge's perspectiveLH rows:
// base row2 = (0, 0, f/(f-n), 1), row3 = (0, 0, -nf/(f-n), 0); reverse-Z
// swaps row2.z <- row3.z - row2.z and row3.z <- -row3.z.
static float4x4 perspectiveLH_ReverseZ(float fovY, float aspect, float zNear, float zFar)
{
    float4x4 r{};
    float yScale = 1.0f / tanf(fovY * 0.5f);
    float xScale = yScale / aspect;
    r.m[0][0] = xScale;
    r.m[1][1] = yScale;
    r.m[2][2] = -zNear / (zFar - zNear);
    r.m[2][3] = zNear * zFar / (zFar - zNear);
    r.m[3][2] = 1.0f;
    return r;
}

struct ScreenVertex
{
    float x, y, z;
};

// Shared clip -> screen-space transform used by both filter variants.
static void toScreenSpace(const float4 clip[3], float2 windowSize, ScreenVertex out[3], int& behind)
{
    behind = 0;
    for (int i = 0; i < 3; ++i)
    {
        float4 p = clip[i];
        if (p.w < 0.0f)
        {
            ++behind;
            p.w *= -1.0f;
        }
        float ndcX = p.x / p.w;
        float ndcY = p.y / p.w;
        out[i] = { roundf(((ndcX * 0.5f + 0.5f) * windowSize.x) * 256.0f) / 256.0f - 0.5f,
                   roundf(((-ndcY * 0.5f + 0.5f) * windowSize.y) * 256.0f) / 256.0f - 0.5f,
                   p.z / p.w };
    }
}

struct CullResult
{
    bool oldBehavior;
    bool newBehavior;
};

// Models the frustum branch of TriangleFiltering.h.fsl (the shared helper).
static CullResult filterHeader(const float4 clip[3], float2 windowSize)
{
    ScreenVertex ss[3];
    int behind = 0;
    toScreenSpace(clip, windowSize, ss, behind);

    float minx = std::min({ ss[0].x, ss[1].x, ss[2].x });
    float maxx = std::max({ ss[0].x, ss[1].x, ss[2].x });
    float miny = std::min({ ss[0].y, ss[1].y, ss[2].y });
    float maxy = std::max({ ss[0].y, ss[1].y, ss[2].y });
    bool outsideXY = (maxx + 0.5f < 0.0f) || (maxy + 0.5f < 0.0f) || (minx - 0.5f > windowSize.x) || (miny - 0.5f > windowSize.y);

    bool oldCull = (behind > 0) || outsideXY;
    bool newCull = (behind == 3) || outsideXY;
    return { oldCull, newCull };
}

// Models the frustum branch of TriangleFiltering.comp.fsl (the active filter).
static CullResult filterComp(const float4 clip[3], float2 windowSize)
{
    ScreenVertex ss[3];
    int behind = 0;
    toScreenSpace(clip, windowSize, ss, behind);

    float minx = std::min({ ss[0].x, ss[1].x, ss[2].x });
    float maxx = std::max({ ss[0].x, ss[1].x, ss[2].x });
    float miny = std::min({ ss[0].y, ss[1].y, ss[2].y });
    float maxy = std::max({ ss[0].y, ss[1].y, ss[2].y });
    float2 lo{ floorf(minx), floorf(miny) };
    float2 hi{ ceilf(maxx), ceilf(maxy) };

    bool outsideXY = (hi.x < 2.0f) || (hi.y < 1.0f) || (lo.x > windowSize.x - 1.0f) || (lo.y > windowSize.y - 1.0f);

    bool oldClip = behind > 2;
    bool oldFar  = ss[0].z <= 0.0f;
    bool oldCull = oldClip || outsideXY || oldFar;

    bool newClip = behind > 2;
    bool newFar  = (ss[0].z <= 0.0f) && (ss[1].z <= 0.0f) && (ss[2].z <= 0.0f);
    bool newCull = newClip || outsideXY || newFar;

    return { oldCull, newCull };
}

// Ground truth: clip the triangle against w >= 0 (Sutherland-Hodgman), then
// test whether any pixel center inside the viewport falls in the polygon.
static bool groundTruthVisible(const float4 clip[3], float2 windowSize)
{
    if (clip[0].w < 0.0f && clip[1].w < 0.0f && clip[2].w < 0.0f)
        return false;

    std::vector<float4> input{ clip[0], clip[1], clip[2] };
    std::vector<float4> outp;
    for (size_t i = 0; i < input.size(); ++i)
    {
        const float4& cur = input[i];
        const float4& nxt = input[(i + 1) % input.size()];
        float cs = cur.w, ns = nxt.w;
        bool cin = cs >= 0.0f, nin = ns >= 0.0f;
        float t = cs / (cs - ns);
        float4 inter{ cur.x + (nxt.x - cur.x) * t, cur.y + (nxt.y - cur.y) * t,
                      cur.z + (nxt.z - cur.z) * t, 0.0f };
        if (cin && nin)
            outp.push_back(nxt);
        else if (cin && !nin)
            outp.push_back(inter);
        else if (!cin && nin)
        {
            outp.push_back(inter);
            outp.push_back(nxt);
        }
    }
    if (outp.empty())
        return false;

    struct P { float x, y; };
    std::vector<P> px;
    for (const float4& p : outp)
    {
        float w = fabsf(p.w);
        px.push_back({ (p.x / w * 0.5f + 0.5f) * windowSize.x, (-p.y / w * 0.5f + 0.5f) * windowSize.y });
    }

    auto inside = [&](P p) {
        bool hasPos = false, hasNeg = false;
        for (size_t i = 0; i < px.size(); ++i)
        {
            const P& a = px[i];
            const P& b = px[(i + 1) % px.size()];
            float cross = (p.x - a.x) * (b.y - a.y) - (b.x - a.x) * (p.y - a.y);
            if (cross > 0.0f) hasPos = true;
            if (cross < 0.0f) hasNeg = true;
            if (hasPos && hasNeg) return false;
        }
        return true;
    };

    for (int y = 0; y < (int)windowSize.y; y += 4)
        for (int x = 0; x < (int)windowSize.x; x += 4)
            if (inside({ x + 0.5f, y + 0.5f }))
                return true;
    return false;
}

int main()
{
    const float2 window{ 1920.0f, 1080.0f };
    const float pi = 3.14159265f;
    const float zNear = 10.0f, zFar = 1000.0f;
    const float4x4 vp = perspectiveLH_ReverseZ(90.0f * pi / 180.0f, window.x / window.y, zNear, zFar);

    struct Case { const char* name; float4 world[3]; };
    std::vector<Case> cases = {
        { "fully in front", { {0, 0, 20, 1}, {10, 0, 20, 1}, {0, 10, 20, 1} } },
        { "1 vertex behind camera", { {0, 0, 20, 1}, {10, 0, 20, 1}, {0, 10, -5, 1} } },
        { "2 vertices behind camera", { {0, 0, 20, 1}, {30, 0, -8, 1}, {0, 30, -8, 1} } },
        { "vertex0 behind camera", { {0, 10, -5, 1}, {0, 0, 20, 1}, {10, 0, 20, 1} } },
        { "vertex0 behind, wide straddle", { {0, 30, -8, 1}, {-30, 0, 20, 1}, {30, 0, 20, 1} } },
        { "all behind camera", { {0, 0, -20, 1}, {10, 0, -20, 1}, {0, 10, -20, 1} } },
        { "off screen right", { {500, 0, 20, 1}, {520, 0, 20, 1}, {500, 20, 20, 1} } },
        { "edge straddle + behind", { {-30, 0, 20, 1}, {30, 0, 20, 1}, {0, 30, -6, 1} } },
        // One vertex beyond the far plane while the other two cover the screen.
        { "far plane straddle", { {0, 40, 5000, 1}, {0, 0, 50, 1}, {40, 0, 50, 1} } },
        { "beyond far plane", { {0, 0, 5000, 1}, {10, 0, 5000, 1}, {0, 10, 5000, 1} } },
    };

    int headerOldFalse = 0, headerNewFalse = 0, compOldFalse = 0, compNewFalse = 0;
    int headerMissedCulls = 0, compMissedCulls = 0;
    for (const Case& c : cases)
    {
        float4 clip[3] = { mul(vp, c.world[0]), mul(vp, c.world[1]), mul(vp, c.world[2]) };
        CullResult header = filterHeader(clip, window);
        CullResult comp   = filterComp(clip, window);
        bool visible = groundTruthVisible(clip, window);

        if (visible && header.oldBehavior) ++headerOldFalse;
        if (visible && header.newBehavior) ++headerNewFalse;
        if (visible && comp.oldBehavior) ++compOldFalse;
        if (visible && comp.newBehavior) ++compNewFalse;
        // The shared header helper only tests near plane and XY bounds; the
        // far-plane decision lives in the active comp filter, so exclude the
        // pure far-plane case from its missed-cull accounting.
        if (!visible && !(c.world[0].z > zFar && c.world[1].z > zFar && c.world[2].z > zFar) && !header.newBehavior)
            ++headerMissedCulls;
        if (!visible && !comp.newBehavior) ++compMissedCulls;

        std::printf("%-28s visible=%d  header(old=%d new=%d)  comp(old=%d new=%d)\n", c.name, visible,
                    header.oldBehavior, header.newBehavior, comp.oldBehavior, comp.newBehavior);
    }

    // Determinism stress: fixed input must always produce the same answer.
    float4 fixed[3] = { mul(vp, {0, 0, 20, 1}), mul(vp, {10, 0, 20, 1}), mul(vp, {0, 10, -5, 1}) };
    CullResult first = filterHeader(fixed, window);
    for (int i = 0; i < 100000; ++i)
    {
        CullResult r = filterHeader(fixed, window);
        if (r.newBehavior != first.newBehavior)
        {
            std::printf("NON-DETERMINISTIC RESULT at iteration %d\n", i);
            return 3;
        }
    }

    std::printf("\nheader false culls (old=%d new=%d, missed=%d), comp false culls (old=%d new=%d, missed=%d)\n",
                headerOldFalse, headerNewFalse, headerMissedCulls, compOldFalse, compNewFalse, compMissedCulls);
    if (headerNewFalse != 0 || compNewFalse != 0 || headerMissedCulls != 0 || compMissedCulls != 0)
        return 1;
    std::printf("PASS: zero false culls after fix (header had %d, comp had %d); deterministic over 100k runs.\n",
                headerOldFalse, compOldFalse);
    return 0;
}
