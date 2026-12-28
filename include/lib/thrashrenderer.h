#ifndef LIB_THRASHRENDERER_H_
#define LIB_THRASHRENDERER_H_

#include <lib/app.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <condition_variable>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace nfs
{

class Renderer;

/* The texture formats the game's textures come in. */
enum TextureFormat
{
    TF_RGB_565,
    TF_ARGB_1555,
    TF_ARGB_4444,
    TF_ARGB_8888,   // four bytes a texel; the rest are two
};

/* Where blending takes the destination by: one less the source's alpha, or
 * whole. */
enum AlphaBlend
{
    AB_1mSrcAlpha,
    AB_1
};

/* What the renderer was handed since the last look (NFS_TICK_TRACE). */
struct DrawCounters
{
    unsigned triangles = 0;
    unsigned fogged = 0;
    unsigned fogTables = 0;   // a table that differs from the one before
    unsigned drawCalls = 0;   // batches with triangles in them
    unsigned emptyCalls = 0;  // state changes with no triangle since the last
    unsigned merged = 0;      // batches joined to the one before, the same state
    unsigned cut = 0;         // clamped far out, cut along the texture's edges
    unsigned frames = 0;
};

/* 32 bytes: position and Glide's depth, the colour, s/w, t/w and 1/w, and the
 * layer of its texture's page (0..255: a page has 256 at most, takeSlot) and its
 * fog, 0 where it has none (finishTriangle, finishDraw). */
struct ThrashVertex
{
    float           x, y, z;
    nfs::u32      color;
    float           u, v, oow;
    nfs::u8       layerFog[4];  // the layer, 0, the fog, 0
};
static_assert(sizeof(ThrashVertex) == 32, "the attribute offsets in thrashrenderer.cpp assume this layout");

struct ThrashDraw;

/* The THRASH driver's renderer: what the game draws through it, straight to
 * OpenGL ES, with nothing of the Voodoo2 emulated under it.
 *
 * Each of the game's textures is a texture of OpenGL's, with the mipmap chain
 * the game supplies, and the GPU filters, wraps and clamps it in one fetch.
 * Only a texture drawn with a chroma key is still filtered by hand: the
 * Voodoo2 keyed texels out before filtering, which no GPU filter does.  The
 * triangles are batched by their state and drawn on the GL thread
 * (lib/glthread.h), with the Voodoo's fog table, its 16-bit depth steps where
 * the GPU's depth is finer, its clip window, and far texture coordinates
 * brought back. */
class ThrashRenderer
{
public:
    explicit ThrashRenderer(Renderer* renderer);
    ~ThrashRenderer();

    /* `toWindow`: the frame that a clear of all of the target begins may be drawn straight to the window
     * (Renderer::windowTakesPicture), for nothing is drawn over its picture once it is shown. */
    void clear(nfs::u32 color, bool toWindow = false);
    void swap();
    void render(nfs::u32 buffer);
    void setZWrite(bool enable);
    bool zWrite() const { return m_zBuffer; }
    void setZTest(bool enable);
    /* The depth compared ALWAYS rather than LEQUAL while the test is on: it
     * still writes, as the Voodoo did (the rear-view mirror resets its
     * rectangle's depth so). */
    void setDepthAlways(bool always);
    void setAlphaBlendDst(AlphaBlend method);
    void setDither(bool enable);
    void setCullMode(nfs::u32 mode);
    void setChromakeyMode(bool enable);
    /* Each texture axis wrapped or clamped. */
    void setTexClampMode(bool wrapS, bool wrapT);
    void setChromakeyValue(nfs::u32 color);
    void setClipWindow(nfs::u32 minX, nfs::u32 minY, nfs::u32 maxX, nfs::u32 maxY);
    void setGamma(float correction);
    void setColorFactor(float colorFactor);
    void setAlphaFactor(float alphaFactor);
    void setFogMode(nfs::u32 mode);
    void setFogColor(nfs::u32 color);
    void setFogTable(const nfs::u8* table);
    /* The port's wide fog change: the projection of the view being drawn -- its centre and its scales,
     * screen pixels for a tangent of one -- so that a triangle fogged from now on looks its fog up by its
     * distance from the eye rather than by its depth alone.  A scale of 0 gives the game's depth fog back. */
    void setFogProjection(float centreX, float centreY, float scaleX, float scaleY);
    /* The alpha the fragment must pass (the game compares GREATER).  A triangle whose corners are all under it has
     * no such fragment, and is not taken (cutWhole). */
    void setAlphaTestRef(nfs::u32 value);
    /* What is drawn of the cabin, which is in front of the whole view and which the game draws last: a cover, opaque
     * all over, every texel it is drawn with too, or what lies round the covers, on no pixel of theirs.  The renderer
     * draws the covers first where it may (DrawPlan), and what they hide is never coloured. */
    enum Cabin : nfs::u8 { kNoCabin, kCover, kRoundCovers };
    void setCabin(Cabin part);
    /* The texture downloaded to `address`.  Every triangle is drawn with one: with the combine factors at 0,
     * a white one is to be selected. */
    void setTexture(nfs::u32 tmu, nfs::u32 address);
    /* `track` a texture of the track's: if it is one of 1555 with holes, its whole polygons are drawn with
     * hard edges (Batch::cutOut). */
    void setTextureData(nfs::u32 tmu, nfs::u32 address, const void* data,
                        nfs::u32 largeMipmap, nfs::u32 smallMimmap, TextureFormat format, bool track = false);
    /* A picture of the port's, `width` by `height` texels at `address`: one
     * level, any size, the texels in the format's own layout row after row (a
     * shape's, as an FSH file holds it).  Drawn as the game's textures are,
     * selected by the address, and given up with them (resetTextures). */
    void setPictureData(nfs::u32 address, const void* data, nfs::u32 width, nfs::u32 height,
                        TextureFormat format);
    /* THRASH_treset: every texture given up, but those at addresses below kOwnAddresses, the window's own. */
    void resetTextures();
    static constexpr nfs::u32 kOwnAddresses = 8;

    /* A triangle: room for it in the batch, which the driver fills -- x, y, z
     * (Glide's 1/z), the colour as bytes, r | g << 8 | b << 16 | a << 24, u
     * and v (s/w, t/w) and 1/w -- and then hands to finishTriangle, which
     * brings far texture coordinates back and marks the three with the
     * combine and the fog they are drawn with.  Nothing else may be drawn in
     * between. */
    ThrashVertex* reserveTriangle()
    {
        makeRoom();
        return m_vertices + m_vertexCount;
    }
    void finishTriangle(ThrashVertex* corners);

    /* A quad, triangles a b c and c d a: its four corners filled in that order, as reserveTriangle's are.
     * finishQuad keeps the four, drawn through indices (Batch::quadEnd), where the triangles would have had
     * the same corners a and c; else it lays out the two triangles, for which there is room. */
    ThrashVertex* reserveQuad()
    {
        makeRoom();
        return m_vertices + m_vertexCount;
    }
    void finishQuad(ThrashVertex* corners);

    /* Triangles of a model's part, whose corners have numbers and stand in several of them each: a corner is put
     * down once and the triangles name it, nothing else being drawn while the run is open.  openRun begins one of
     * `triangles` at most, `full` whether all their corners are opaque -- another way of drawing, and another run;
     * each triangle then adds its corners' places to `index`, `vertex` counting up for each corner put down
     * (corner), and closeRun has the renderer take them.
     * A corner's place is known by its number (Known) while `stamp` is that of the run: a corner put down in the
     * batch that is open, with the texture and the state it is drawn with.  A part begins with forgetCorners, for
     * its numbers are its own. */
    struct Known
    {
        nfs::u32 stamp = 0, vertex = 0;
    };
    struct OpenRun
    {
        ThrashVertex* vertices;
        nfs::u32 vertex;
        nfs::u32* index;
        nfs::u32* begun;   // where `index` began
        Known* known;
        nfs::u32 stamp;
        nfs::u8 layerFog[4];

        /* The corner `number` put down, filled as reserveTriangle's are but for what this adds. */
        ThrashVertex& corner(nfs::u32 number)
        {
            known[number] = { stamp, vertex };
            ThrashVertex& out = vertices[vertex++];
            std::memcpy(out.layerFog, layerFog, sizeof layerFog);
            return out;
        }
    };
    /* None of the corners put down so far is to be found again; numbers under `corners` come next. */
    void forgetCorners(nfs::u32 corners);
    OpenRun openRun(bool full, nfs::u32 triangles);
    void closeRun(const OpenRun& run);
    /* A run's triangles must have no texture coordinate to bring back (rebase), which is worked out by the
     * triangle: whether a corner has one. */
    bool toBringBack(const ThrashVertex& corner) const
    {
        return (m_wrapS && isFar(corner.u, corner.oow)) || (m_wrapT && isFar(corner.v, corner.oow));
    }
    // A texture coordinate more than four repeats from the origin.
    static bool isFar(float coord, float oow) { return std::fabs(coord) > 1024.f * oow; }

    // A draw's vertices at most, as many as 16 bits can name (placeIndices): a race's frame has some 20 thousand.
    static const nfs::u32 s_maxVertices = 1u << 16;
    // The corners of a draw's triangles, three each, however few vertices they stand on.
    static const nfs::u32 s_maxCorners = 1u << 18;

    /* The counters since the last look, and those counted into. */
    static DrawCounters takeCounters();
    static DrawCounters& counters() { return s_counters; }

    /* One batch: the state it is drawn with, and the triangles up to `end`. */
    struct Batch
    {
        nfs::u32 end;
        nfs::u32 quadEnd;     // the quads of the draw (ThrashDraw::quads) up to its end
        nfs::u32 runEnd;      // and the runs (ThrashDraw::runs)
        nfs::u32 cornerEnd;   // the corners of the draw's triangles up to its end, three each
        nfs::u32 page;        // the texture's page: index into m_glPages on the GL thread
        nfs::u32 shape;       // the first page of that page's shape (Page::shape), for trace_render
        nfs::u32 levels;      // its mipmap levels, for the hand-filtered chroma key
        int format;             // 0 RGBA8, 1 565, 2 1555, 3 4444: how the chroma key compares
        bool wrapS, wrapT;
        bool zTest, zTestAlways, zBuffer, alphaBlend, cull, chromaKey;
        nfs::u32 cullMode;
        nfs::u32 clipMinX, clipMinY, clipMaxX, clipMaxY;
        float gamma;
        int fogTable;
        // Of its triangles, not of the state: one may be cut by the alpha test; one is fogged; each blended one has
        // the same colour at its three corners (program).
        bool mayKill = true, fogged = true, oneColour = false;
        // The colour of the fogged ones' fog, 0xrrggbb: each view of a split screen may have its own.
        nfs::u32 fogColor = 0;
        /* Opaque, drawn without blending, which gives each pixel the colour blending gave it (finishTriangle):
         * a state of its own, as it turns blending off. */
        bool solid = false;
        /* Cut-outs of the track's (leaves, fences, lattices: finishCorners), each pixel drawn whole or not at all:
         * the program's part for them, kCut or kCut | kLift, and no blending; 0 for the rest.  A state as well.
         * Without zBuffer, as only a step has them: hidden ones, drawn last (DrawPlan), blended by an alpha of 1 or
         * 0. */
        int cutOut = 0;
        Cabin cabin = kNoCabin;  // setCabin's, a cover only when solid: a state of its own
    };

    /* A part of the target in its pixels, up to `maxX` and `maxY`; empty when they are not past the others. */
    struct Area
    {
        nfs::u32 minX = 0, minY = 0, maxX = 0, maxY = 0;
        bool empty() const { return maxX <= minX || maxY <= minY; }
    };
    /* One call of the GPU's: batches of one state drawn together (DrawPlan), or the sky's, which is drawn after
     * what hides it, or a cover, before what it hides. */
    struct Step
    {
        Batch state;              // the batches', put together as flush puts together two in a row
        nfs::u32 first, end;      // the vertices its indices name lie between these
        nfs::u32 indexAt;         // where they begin in ThrashDraw::order
        nfs::u32 corners;         // and how many: three a triangle
        /* The sky's: 1, the clear's, seen where nothing was drawn.  A cover's drawn first: before all it hides; the
         * instruments' too, where the rear-view mirror is drawn before them, and its sky's nearer still.
         * 0: the vertices' own. */
        float depth;
    };

    /* A triangle's work left to the finisher's thread (finishDraw): its far wrapped texture coordinates, of the
     * three corners from `first` on, brought back. */
    struct Finish
    {
        nfs::u32 first;
        bool wrapS, wrapT;
    };
    /* And the fog, of corners put down one after another, whichever polygons they are of: from the draw's table
     * `table`, looked up through its projection `view` (setFogProjection; the first is none). */
    struct Fog
    {
        nfs::u32 first, end;
        nfs::u16 table, view;
    };

    /* A run of triangles that share their corners (openRun), nothing else drawn between them: the vertices
     * put down for them, `first` to `end` -- none, where all their corners were in the batch already -- and theirs
     * of the draw's indices, three a triangle. */
    struct Run
    {
        nfs::u32 first, end;
        nfs::u32 indexFirst, indexEnd;
    };

    /* What a watcher of the renderer sees: all it hands the GL thread, as it hands it.  None
     * in the game. */
    struct Watcher
    {
        virtual ~Watcher() = default;
        virtual void drawn(const ThrashDraw& draw) = 0;
        virtual void uploaded(nfs::u32 index, nfs::u32 size, nfs::u32 levels, TextureFormat format,
                              bool fresh, const std::vector<nfs::u8>& texels) = 0;
        virtual void cleared(nfs::u32 color, nfs::u32 clipMinX, nfs::u32 clipMinY, nfs::u32 clipMaxX,
                             nfs::u32 clipMaxY) = 0;
        virtual void swapped() = 0;
        virtual void rendered(nfs::u32 buffer) = 0;
        virtual void released(const std::vector<nfs::u32>& indices) = 0;
    };
    static void watch(Watcher* watcher) { s_watcher = watcher; }
    /* The game thread's side of the renderer, but for the fog's projection (setFogProjection) and what is worked
     * out from the rest (solid, the cut-outs, the textures' pages, the batches' fog colour): what is
     * pending, the textures as it keeps them, the state it draws with -- for a
     * check to compare after each call of the driver. */
    void snapshot(std::vector<nfs::u32>& out) const;

private:
    friend struct ThrashDraw;

    /* A texture of the game's, as the game thread knows it: the index of its
     * GL texture, its size and levels, and the render pass it was last
     * selected in. */
    static constexpr nfs::u32 kNoPage = 0xffffffffu;
    struct Texture
    {
        nfs::u32 index;
        nfs::u32 size;
        nfs::u32 levels;
        nfs::u32 useStamp;
        int format;
        // Where it lives: its page (kNoPage before its first download) and layer, whether every texel of it is
        // opaque, and how its whole polygons are cut (Batch::cutOut).
        nfs::u32 page = kNoPage;
        nfs::u32 layer = 0;
        bool opaque = false;
        int cutOut = 0;
    };

    /* A page: an array texture of OpenGL's, of textures of one size, level count and format, each a
     * layer.  Textures on one page draw in one batch, the layer the vertex's own; the game thread keeps
     * which layers are taken.  The port's pictures (setPictureData) have pages of their own. */
    struct Page
    {
        nfs::u32 width, height, levels;
        TextureFormat format;
        bool picture;
        nfs::u32 shape;      // the first page of this size, level count and format: its own index, or an earlier one
        nfs::u32 capacity;
        std::vector<nfs::u32> free;  // layers to hand out, the lowest last
    };
    struct Slot
    {
        nfs::u32 page, layer;
    };
    Slot takeSlot(nfs::u32 width, nfs::u32 height, nfs::u32 levels, TextureFormat format, bool picture);
    void giveSlot(Texture& texture);
    // A texture's place made ready for its new shape: kept when the page fits it, else another taken.
    void placeTexture(Texture& texture, nfs::u32 width, nfs::u32 height, nfs::u32 levels, TextureFormat format,
                      bool picture);

    /* A compiled variant of the fragment shader (g_fragmentShader), with the uniforms' places and the
     * values this program was last given. */
    struct Program
    {
        unsigned int id = 0;
        int scale = -1, depthFrom = -1, fogColor = -1, alphaRef = -1, chromaKeyColor = -1, gamma = -1,
            wrap = -1, levels = -1, format = -1;
        unsigned serial = 0;  // the draw its per-draw uniforms were set for
        float depthFromSet = 0.f, gammaSet = -1.f, levelsSet = -1.f, wrapSSet = -1.f, wrapTSet = -1.f;
        int formatSet = -1;
        nfs::u32 fogColorSet = 0xffffffffu;  // no colour
    };
    static constexpr int kKill = 1, kFog = 2, kGamma = 4, kChroma = 8, kCut = 16, kLift = 32,
                         kFlat = 64, kFade = 128, kVariants = 256;
    Program& program(int variant);

    void initGl();
    void compileShaders();
    void bindTarget();
    void clearFrame(nfs::u32 color, nfs::u32 clipMinX, nfs::u32 clipMinY,
                    nfs::u32 clipMaxX, nfs::u32 clipMaxY, bool toWindow);
    void setScissor(nfs::u32 minX, nfs::u32 minY, nfs::u32 maxX, nfs::u32 maxY) const;
    void flush();
    void makeRoom()
    {
        if (m_vertexCount + 6 > s_maxVertices || m_cornerCount + 6 > s_maxCorners)
            renderPending();
    }
    bool cutWhole(const ThrashVertex* corners, nfs::u32 count) const;
    bool settle(bool full);
    void finishCorners(ThrashVertex* corners, nfs::u32 count, bool full);
    void fogTo(nfs::u32 end);
    void renderPending(bool last = false);  // `last`: nothing more is drawn in the frame
    void drawPending(const ThrashDraw& draw);
    std::size_t placeIndices(const ThrashDraw& draw);
    void upload(Slot slot, nfs::u32 capacity, nfs::u32 width, nfs::u32 height, nfs::u32 levels,
                TextureFormat format, const std::vector<nfs::u8>& texels);

    static DrawCounters s_counters;
    static Watcher* s_watcher;

private:
    Renderer*               m_renderer;
    // The GL thread's.
    unsigned int            m_depthBuffer;
    unsigned int            m_framebuffer;
    unsigned int            m_vertexBuffer;
    unsigned int            m_vertexArray;
    /* The vertex buffer as a ring (drawPending): each draw's vertices written after the last's, unsynchronised,
     * and the buffer's storage given up for a new one when the ring is full -- the GPU may still be reading
     * the old, and the driver keeps it for that. */
    std::size_t             m_ringBytes = 0;
    std::size_t             m_ringAt = 0;
    // The indices of the batches with quads or runs in them, a ring as the vertices' is.
    unsigned int            m_indexBuffer = 0;
    std::size_t             m_indexRingAt = 0;
    unsigned int            m_vertexShader = 0, m_flatVertexShader = 0;  // the second for kFlat
    Program                 m_programs[kVariants];
    unsigned                m_drawSerial = 0;
    unsigned int            m_samplers[8];  // [wrapS + 2 * wrapT + 4 for a texture of one level]
    // What the target has attached (bindTarget): the picture's texture, and its size then.
    unsigned int            m_attachedTexture = 0;
    nfs::u32                m_attachedWidth = 0, m_attachedHeight = 0;
    std::vector<unsigned int> m_glPages;  // by page; 0 until its first upload
    // GL thread: the frame began by clearing all of the depth, so it need not be kept past the frame.
    bool                    m_depthClearedWhole = false;
    /* The frame under way goes to the window, upside down for OpenGL, whose window has its first row at the bottom;
     * and the picture's texture has not had the last frames, which went there. */
    bool                    m_inWindow = false;
    bool                    m_pictureOld = false;
    int                     m_toldInWindow = -1;  // which way the log was told last
    bool                    m_invalidateDepth = true;  // whether the driver may be told so (initGl)
    std::size_t             m_pageBytes = 0;  // of all the pages made (upload)

    // The game thread's.
    Area                    m_cleared;  // of the target, since anything was last drawn (ThrashDraw::cleared)
    ThrashVertex*           m_vertices;
    nfs::u32              m_vertexCount;
    std::vector<Batch>      m_batches;
    std::unordered_map<nfs::u32, Texture> m_textures;  // by the address the game downloaded to
    nfs::u32              m_nextTexture;
    nfs::u32              m_texture;
    nfs::u32              m_textureLevels;
    int                     m_textureFormat;
    // The current texture's page and layer, whether it is opaque, and how it is cut (Batch::cutOut).
    nfs::u32              m_texturePage = kNoPage;
    nfs::u32              m_textureLayer = 0;
    bool                    m_textureOpaque = false;
    int                     m_textureCutOut = 0;
    std::vector<Page>       m_pages;
    // Layers given up while triangles that may use them are pending: free at the next renderPending.
    std::vector<Slot>       m_heldSlots;
    // Of the triangles since the last flush: one may be cut by the alpha test; one is fogged; the blended ones
    // have a colour each (Batch::oneColour).
    bool                    m_pendingKill = false;
    bool                    m_pendingFog = false;
    bool                    m_pendingOneColour = true;
    // Whether the triangles since the last flush are solid (Batch::solid), and how they are cut (Batch::cutOut).
    bool                    m_solid = false;
    int                     m_cutOut = 0;
    Cabin                   m_cabin = kNoCabin;
    nfs::u32              m_renderStamp;
    std::vector<std::array<float, 64>> m_fogTables;
    std::vector<Finish>     m_finishes;
    std::vector<Fog>        m_fogs;
    std::vector<nfs::u32>   m_quads;  // the first corners of the quads among the vertices, in order
    nfs::u32              m_cornerCount = 0;  // the pending triangles' corners, three each
    /* openRun's: the runs, and their indices by the draw's vertices, m_indexCount of them in m_indices, which is
     * as long as it has had to be; the corners by their numbers. */
    std::vector<Run>        m_runs;
    std::vector<nfs::u32>   m_indices;
    nfs::u32              m_indexCount = 0;
    std::vector<Known>      m_known;
    nfs::u32              m_cornerStamp = 1;
    bool                    m_runFogged = false;
    int                     m_fogTableIndex;
    std::vector<std::array<float, 4>> m_fogViews;  // centre x, y, scale x, y; the first none
    int                     m_fogViewIndex = 0;
    nfs::u16              m_fogViewNow = 0;  // the same, but the first where that is no projection
    nfs::u8               m_fogTableRaw[64];
    bool                    m_fogTableValid;
    nfs::u32              m_fogMode;
    nfs::u32              m_fogColor;  // 0xrrggbb
    float                   m_alphaTestRef;
    nfs::u32              m_leastShown = 0;  // the same as a colour's top byte (cutWhole)
    float                   m_colorFactor;
    float                   m_alphaFactor;
    bool                    m_zBuffer;
    bool                    m_zTest;
    bool                    m_depthAlways;
    bool                    m_alphaBlend;
    bool                    m_cull;
    bool                    m_chromaKey;
    bool                    m_wrapS;
    bool                    m_wrapT;
    nfs::u32              m_cullMode;
    nfs::u32              m_chromaKeyColor;
    nfs::u32              m_clipMinX;
    nfs::u32              m_clipMinY;
    nfs::u32              m_clipMaxX;
    nfs::u32              m_clipMaxY;
    float                   m_gamma;
};

/* What renderPending() hands the GL thread: the vertices, the batches and the
 * state the whole draw shares. */
struct ThrashDraw
{
    ThrashVertex*                       vertices;
    nfs::u32                          vertexCount;
    std::vector<ThrashRenderer::Batch>  batches;
    std::vector<std::array<float, 64>>  fogTables;
    std::vector<std::array<float, 4>>   fogViews;
    float                               alphaTestRef;
    nfs::u32                          chromaKeyColor;
    nfs::u32                          width;
    nfs::u32                          height;
    std::vector<ThrashRenderer::Finish> finishes;
    std::vector<ThrashRenderer::Fog>    fogs;
    /* The first corners of its quads, each four vertices for two triangles; its runs, with their indices, by the
     * draw's vertices; the rest are three vertices a triangle. */
    std::vector<nfs::u32>             quads;
    std::vector<ThrashRenderer::Run>    runs;
    std::vector<nfs::u32>             indices;  // the first indexCount of them
    nfs::u32                          indexCount = 0;
    // The part of the target just cleared, the clear's depth all over it: empty when there is none.
    ThrashRenderer::Area                cleared;
    bool                                last;  // of its frame
    // What the GPU is asked for, in order, and the vertices of all its triangles (DrawPlan).
    std::vector<ThrashRenderer::Step>   steps;
    std::vector<nfs::u32>             order;
    // Set by the finisher's thread once the triangles are done; the GL thread waits for it.
    std::mutex                          finishing;
    std::condition_variable             finished;
    bool                                ready = false;
};

}

#endif
