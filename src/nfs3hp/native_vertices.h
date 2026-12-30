#ifndef NFS3HP_NATIVE_VERTICES_H
#define NFS3HP_NATIVE_VERTICES_H

#include "native_arena.h"

#include <game_extended.h>

#include <cstdint>
#include <cstring>

/* native_vertices.cpp's typed functions that other files call as C++.  Some call
 * on into the game's other functions or the driver, or read only the thread's x87 mode:
 * floats at single precision to nearest, again through the emulated FPU should a value leave a
 * float's range. */
namespace nfs3hp
{
namespace vertices
{

// What nearestBlock found: the nearest block, -1 for none, and the blocks looked at.
struct NearestBlock
{
    nfs::u32 block;
    std::int32_t looked;
    std::int32_t count;
};

// The game's 0x41a970: `count` vertices of an object at `in` into the view `view`'s space and onto
// the screen at `out`, each given its colour from the list at `colours`.
void colouredVerticesOf(nfs::App* app, nfs::u32 view, nfs::u32 count, nfs::u32 in,
                        nfs::u32 colours, nfs::u32 out);
// The game's 0x41aab0: how far apart the points at `a` and `b` are on the ground, as the game measures it.
nfs::u32 groundDistanceAt(nfs::App* app, nfs::u32 a, nfs::u32 b);
// The game's 0x41e0f0: the track block nearest the point at `point`.
NearestBlock nearestBlock(nfs::App* app, nfs::u32 point);
// nearestBlock's block, what the game's callers take.
inline nfs::u32 nearestBlockTo(nfs::App* app, nfs::u32 point)
{
    return nearestBlock(app, point).block;
}
// The game's 0x4968a0: the height of the point p brought onto the ground plane of the frame
// `matrix` at o.
float groundHeight(nfs::App* app, nfs::u32 matrix, const float (&o)[3], const float (&p)[3]);
// The same on a plane (12 floats) the caller holds.
float groundHeight(const float* matrix, const float (&o)[3], const float (&p)[3]);
inline float groundHeightAt(const float* matrix, float ox, float oy, float oz, float px, float py,
                            float pz)
{
    const float o[3] = {ox, oy, oz};
    const float p[3] = {px, py, pz};
    return groundHeight(matrix, o, p);
}
// groundHeight of o and p as the game's callers hand them, six floats.
inline float groundHeightAt(nfs::App* app, nfs::u32 matrix, float ox, float oy, float oz, float px,
                            float py, float pz)
{
    const float o[3] = {ox, oy, oz};
    const float p[3] = {px, py, pz};
    return groundHeight(app, matrix, o, p);
}
// The game's 0x4972f0: the vector at `vector` made of length 1 in place; its length, 0 for a zero one.
float normaliseVector(nfs::App* app, nfs::u32 vector);
// The game's 0x49d9d0: `count` vertices of an object at `in` by `matrix` and `position` into view
// space and onto the screen at `out`, each given `colour`; the nearest z of them, 65535 for none.
float colouredNearestZ(nfs::App* app, std::int32_t count, nfs::u32 in, nfs::u32 out,
                       nfs::u32 matrix, nfs::u32 position, nfs::u32 colour);
// The game's 0x4bf4c0: `count` vertices of an object at `in` by `matrix` and `position` into view
// space and onto the screen at `out`.
// The same by a matrix (nine floats) and a position (three) the caller holds.
void objectVerticesBy(nfs::App* app, std::int32_t count, nfs::u32 in, const float* matrix,
                      const float* position, nfs::u32 out);
void objectVerticesOf(nfs::App* app, std::int32_t count, nfs::u32 in, nfs::u32 matrix,
                      nfs::u32 position, nfs::u32 out);
// The game's 0x4dffb0 (Add) and 0x4e0000: `count` vectors at `in`, each with the one at `by`, into `out`.
template <bool Add>
void offsetVectorList(nfs::App* app, std::int32_t count, nfs::u32 in, nfs::u32 by, nfs::u32 out);
// The game's 0x4e0050: `count` vectors at `in` times `scale` into `out`.
void scaleVectorList(nfs::App* app, std::int32_t count, nfs::u32 in, const nfs::Extended& scale, nfs::u32 out);
// scaleVectorList by a float, as the game's callers hand it.
inline void scaleVectorsBy(nfs::App* app, std::int32_t count, nfs::u32 in, float scale, nfs::u32 out)
{
    scaleVectorList(app, count, in, scale, out);
}
// The game's 0x4e01c0: the vector at `from` divided by its length into `to`.
void makeUnitVector(nfs::App* app, nfs::u32 from, nfs::u32 to);
// The game's 0x4e01f0: the dot product of the vectors at `a` and `b`, as wide as the x87 holds it.
nfs::ExtendedResult dotProduct(nfs::App* app, nfs::u32 a, nfs::u32 b);
// The game's 0x4e0210: `count` vectors at `in` each dotted with the one at `d`, the floats into `out`.
void dotProductsOf(nfs::App* app, std::int32_t count, nfs::u32 in, nfs::u32 d,
                   nfs::u32 out);
// The game's 0x4e0280: the 3x3 matrix c = a b.
void multiplyMatrix(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c);
// The game's 0x4e03b0: `count` vectors at `in` turned by `matrix` into `out`.
void turnVectors(nfs::App* app, std::int32_t count, nfs::u32 in, nfs::u32 matrix,
                 nfs::u32 out);
// turnVectors by a matrix where the caller holds it.
void turnVectorsBy(nfs::App* app, std::int32_t count, nfs::u32 in, const float* matrix,
                   nfs::u32 out);
// The game's 0x4e0430: `count` points at `in` turned by `matrix` and moved by `move`, into `out`.
void transformPointList(nfs::App* app, std::int32_t count, nfs::u32 in, nfs::u32 matrix,
                        nfs::u32 move, nfs::u32 out);
// The game's 0x4e06a0: the length of the vector at `vector`, as wide as the x87 holds it.
nfs::ExtendedResult vectorLength(nfs::App* app, nfs::u32 vector);

// The same on vectors (three floats) and 3x3 matrices (nine, row by row) the caller holds -- its
// own, or the game's in the arena (&app->getMemory<float>(address)) -- with the same arithmetic.
namespace vec
{
// The game's floats at `address` in the arena, for these.
inline float* floats(nfs::App* app, nfs::u32 address)
{
    return &app->getMemory<float>(address);
}
template <bool Add>
void offset(std::int32_t count, const float* in, const float* by, float* out);
void scale(std::int32_t count, const float* in, const nfs::Extended& scale, float* out);
inline void scaleBy(std::int32_t count, const float* in, float by, float* out)
{
    scale(count, in, by, out);
}
void unit(const float* from, float* to);
nfs::ExtendedResult dot(const float* a, const float* b);
// The game's 0x4e0210: `count` vectors at `in` each dotted with `d`, the floats into `out`.
void dots(std::int32_t count, const float* in, const float* d, float* out);
void multiply(const float* a, const float* b, float* c);
// The game's 0x4e0110: the matrix `from` turned over into `to`, which may be `from`.
void transpose(const float* from, float* to);
// The game's 0x4e03b0: `count` vectors turned by `matrix` (the row vector on the left), in place too.
void turn(std::int32_t count, const float* in, const float* matrix, float* out);
void transform(std::int32_t count, const float* in, const float* matrix, const float* move, float* out);
nfs::ExtendedResult length(const float* vector);
float normalise(float* vector);
// groundDistanceAt on host pointers: two points of three 16.16 words.
nfs::u32 groundDistance(const nfs::u32* a, const nfs::u32* b);
}  // namespace vec

// The game's 0x4c11b0: the triangle a, b, c to the screen; what the code hands back there.
nfs::u32 triangleClipped(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c);
// The game's 0x4c12e0: the quad a, b, c, d to the screen; what the code hands back there.
nfs::u32 quadClipped(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c, nfs::u32 d);
// The same on vertices (eight words each: x, y, depth, 1/w, colour, clip code, u, v) the caller holds; they
// are read, and each gets its depth written.  Nothing handed back: the arena form's answer holds a's address.
void triangleClippedOn(nfs::App* app, nfs::u32* a, nfs::u32* b, nfs::u32* c);
void quadClippedOn(nfs::App* app, nfs::u32* a, nfs::u32* b, nfs::u32* c, nfs::u32* d);
// The game's 0x4c7610: the polygons of the list `list` into the buckets, `start` the stack's word (ret 4); what the code hands back.
nfs::u32 bucketsSortedInto(nfs::App* app, nfs::u32 list, nfs::u32 start);
// The game's 0x4c7790: the frame's polygons of `list` into the depth buckets, `start` the stack's word (ret 4).
void bucketsDepthedInto(nfs::App* app, nfs::u32 list, nfs::u32 start);
// The game's 0x492370: a light's glow for view `view`; `w0` (the lowest) to `w6` the seven stack words (ret 0x1c); what the code hands back.
nfs::u32 lightGlowDrawn(nfs::App* app, nfs::u32 view, nfs::u32 w0, nfs::u32 w1,
                          nfs::u32 w2, nfs::u32 w3, nfs::u32 w4, nfs::u32 w5, nfs::u32 w6);

// The game's 0x4c1e20: `count` quads of the mesh (vertices, quad numbers) drawn; its answer.
nfs::u32 quadMeshDrawn(nfs::App* app, nfs::s32 count, nfs::u32 vertices, nfs::u32 quads);

/* The port's: a car's model, just made ready, looked over for its parts to be drawn whole (native_vertices.cpp); and
 * what is kept of the model at that place forgotten, for it is freed or another is made there. */
void modelMade(nfs::App* app, nfs::u32 object);
void modelForgotten(nfs::u32 object);

/* While there is one, the parts of models put into the open list go there whole, for a list that is drawn by the
 * card's driver and nobody else reads. */
class ListedByParts
{
public:
    explicit ListedByParts(nfs::App* app);
    ~ListedByParts();
    ListedByParts(const ListedByParts&) = delete;
    ListedByParts& operator=(const ListedByParts&) = delete;

private:
    bool m_before;
};
// The kind of such a part's record in the list, after the game's own six.
constexpr nfs::u16 kPartKind = 6;

/* The port's: which polygons of a model's part are drawn -- facing the view and on the screen -- found before the
 * part is lit, and so which of its vertices need it: shadeNormalsOf and envMapCoordsOf do the runs of vertices
 * eachRun has, cullPolygonsOf takes the polygons shown. */
struct PartFaces
{
    static constexpr nfs::u32 kPolygons = 2048, kVertices = 16384;

    bool known = false;               // false: nothing left out, cullPolygonsOf finds out for itself
    bool shown[kPolygons];            // the part's polygons, in their order
    alignas(4) nfs::u8 used[kVertices];  // its vertices: whether a polygon shown has them

    /* Found for part `part` of `object`, once its `count` vertices at `vertices` are on the screen. */
    void find(nfs::App* app, nfs::u32 object, nfs::u32 part, nfs::u32 vertices, nfs::u32 count);

    // None of `count` vertices used, for now.
    void clear(nfs::u32 count) { std::memset(used, 0, (count + 3) & ~nfs::u32(3)); }

    /* work(first, how many) for each run of the vertices used; two runs with only four between them go as one. */
    template <typename Work>
    void eachRun(nfs::u32 count, const Work& work) const
    {
        if (!known)
        {
            work(nfs::u32(0), count);
            return;
        }
        // Four of them at a time, for the lists do as many.
        const auto usedFour = [this](nfs::u32 four) {
            nfs::u32 marks;
            std::memcpy(&marks, used + four * 4, sizeof marks);
            return marks != 0;
        };
        const nfs::u32 fours = (count + 3) / 4;
        for (nfs::u32 i = 0; i < fours; ++i)
        {
            if (!usedFour(i))
                continue;
            nfs::u32 end = i + 1;
            while (end < fours && (usedFour(end) || (end + 1 < fours && usedFour(end + 1))))
                ++end;
            const nfs::u32 last = end * 4 < count ? end * 4 : count;
            work(i * 4, last - i * 4);
            i = end;
        }
    }
};

/* The port's: part `part` of `object`, its `count` vertices at `vertices` on the screen, put into the open list whole,
 * instead of cullPolygonsOf: which of its polygons show, and in `faces`, for `lit` vertices, which of these need
 * the light.  False, and nothing done, where parts do not go whole (ListedByParts) or this one cannot. */
bool partListed(nfs::App* app, PartFaces& faces, nfs::u32 object, nfs::u32 part, nfs::u32 vertices, nfs::u32 count,
                nfs::u32 environment, bool lit);

// The game's 0x49da30: `count` normals of car or object `car` turned by `matrix` into `turned`, lit by the sun into
// its part's records, and the colours of the vertices at `vertices` from them; of the vertices `faces` has.
void shadeNormalsOf(nfs::App* app, const PartFaces& faces, nfs::u32 car, nfs::u32 count, nfs::u32 normals,
                    nfs::u32 turned, nfs::u32 vertices, const float* matrix);
// The game's 0x49db70: `count` normals turned by `matrix` into `turned`, and the sphere-map texture coordinates of
// the vertices at `vertices` from them; of the vertices `faces` has.
void envMapCoordsOf(nfs::App* app, const PartFaces& faces, nfs::u32 count, nfs::u32 normals, nfs::u32 turned,
                    nfs::u32 vertices, const float* matrix);
// The game's 0x49dbf0: part `part`'s polygons of `object` that face the view and are on the screen (`faces`) into
// the draw list, `flag` nonzero to take the vertices' texture coordinates.
void cullPolygonsOf(nfs::App* app, const PartFaces& faces, nfs::u32 object, nfs::u32 part, nfs::u32 flag);
// The game's 0x492980: a headlight's beam for view `view`; the ten stack words as the code pushes them (the lamp's
// x, y, z, the car's matrix, the colour, the length, the far ring's radius, the near one's, the texture's v, the
// depth added), the floats as their bits.
void headlightBeamOf(nfs::App* app, nfs::u32 view, nfs::u32 lampX, nfs::u32 lampY,
                     nfs::u32 lampZ, nfs::u32 carMatrix, nfs::u32 colour, nfs::u32 lengthBits,
                     nfs::u32 farRadiusBits, nfs::u32 nearRadiusBits, nfs::u32 textureVBits, nfs::u32 depthBiasBits);
// The game's 0x4bb5d0: the model car `car` is drawn with in view `view` (0 to 3, -1 for none), its mean depth to
// `out`.
nfs::u32 carDetailOf(nfs::App* app, nfs::u32 view, nfs::u32 car, nfs::u32 out);
// The game's 0x4cbc90: the particles of view `view` (`matrix` its matrix) as quads; the list's head and tail to
// `list`.
void particlesOf(nfs::App* app, nfs::u32 view, nfs::u32 matrix, nfs::u32* list);
// The game's 0x4cb750: the drops on view `view`, on the open list.
void dropsOf(nfs::App* app, nfs::u32 view);
// The game's 0x4cb2c0: the particles moved on a frame; what the code hands back.
nfs::u32 moveParticlesOf(nfs::App* app);
// The game's 0x4c7320: the 800 sorted buckets as one list, its head and tail to `list`.
void gatherSortedList(nfs::App* app, nfs::u32* list);
// The game's 0x4c79a0: the depth buckets as one list (`deep`: the 2000 far ones too), its head and tail to `list`.
void gatherBuckets(nfs::App* app, nfs::u32 deep, nfs::u32* list);
// The game's 0x433a50 and 0x433bb0: the triangles and the quads of a list drawn from `first` on; the record the
// list stopped at.
nfs::u32 triangleListOf(nfs::App* app, nfs::u32 first);
nfs::u32 quadListOf(nfs::App* app, nfs::u32 first);

// 0x41a550 (stdcall, 1 word), 0x4dbef0 (2), 0x41b640 (1), 0x41b300 (2), 0x41ae90 (3), 0x41bf30, 0x4c7790 (1), 0x4c79a0
// as typed cores (the registers and stack words the code takes as parameters); what each hands back is the result.
void trackVerticesCore(nfs::App* app, nfs::u32 view, nfs::u32 count, nfs::u32 in,
                       nfs::u32 out, nfs::u32 record);
// The matrix (nine floats) and the move (three) where the caller holds them.
void objectVerticesListCore(nfs::App* app, const float* matrix, const float* move,
                            nfs::u32 count, nfs::u32 vertices, nfs::u32 colours, nfs::u32 out);
nfs::u32 objectRecordsCore(nfs::App* app, nfs::s32 count, nfs::u32 polygon,
                             nfs::u32 record, nfs::u32 base);
nfs::u32 trackRecordsCore(nfs::App* app, nfs::u32 records, nfs::u32 pieceRow,
                            nfs::u32 pieceColumn, nfs::u32 tail, nfs::u32 head, bool fromInside);
nfs::u32 trackPolygonsCore(nfs::App* app, nfs::u32 view, nfs::u32 pieceRow,
                             nfs::u32 pieceColumn, nfs::u32 records, nfs::u32 tail, nfs::u32 head,
                             bool fromInside);
nfs::u32 boxOutsideCore(nfs::App* app, nfs::u32 view, nfs::u32 corners, nfs::u32 matrix,
                          nfs::u32 move);
void depthBucketsCore(nfs::App* app, nfs::u32 list, nfs::u32 start);
void gatherBucketsCore(nfs::App* app, nfs::u32 deep, nfs::u32 out);
// The same with the pair (first, last) where the caller holds it.
void gatherBucketsTo(nfs::App* app, nfs::u32 deep, nfs::u32* out);
// 0x4c11b0, 0x4c1aa0, 0x4c12e0, 0x434380: a triangle, a triangle by z, a quad to the screen; the polygon records
// from `first` on drawn (the record it stopped at).
nfs::u32 clipTriangleCore(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c);
void clipTriangleByZCore(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c);
nfs::u32 clipQuadCore(nfs::App* app, nfs::u32 a, nfs::u32 b, nfs::u32 c,
                        nfs::u32 d);
nfs::u32 submitPolygonsCore(nfs::App* app, nfs::u32 first);
// The port's: the parts listed whole (partListed) from `first` on drawn; what the list goes on with.
nfs::u32 submitPartsCore(nfs::App* app, nfs::u32 first);
}  // namespace vertices

}  // namespace nfs3hp

#endif
