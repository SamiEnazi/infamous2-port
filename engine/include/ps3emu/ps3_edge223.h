/* ps3_edge223.h -- job 223 (the world's skinned meshes and the loose ones drawn with them): what the whole-job function
 * (libs/spurs/native_jobs/job223.c) needs from the port's mesh code (natives/spu/edge223_native.c and
 * edge223_lists_native.c), which registers it here. */
#ifndef PS3_EDGE223_H
#define PS3_EDGE223_H
#include <stdint.h>

#define EDGE_VERTS 1024u       /* vertices a segment may have */
#define EDGE_BONES 255u        /* a vertex names a matrix by a byte */

/* One mesh segment. Every pointer is readable and long enough (for `verts` rounded up to two). */
typedef struct edge_seg {
    const uint8_t* desc;       /* 0x20 bytes: the queue's entry */
    const uint8_t* info;       /* 0x50 bytes */
    const uint8_t* view;       /* 0x80 bytes: the camera */
    const uint8_t* index;      /* packed indexes, index_n bytes */
    const uint8_t* pos;        /* 9 bytes a vertex: position, normal */
    const uint8_t* tan;        /* 3 bytes a vertex, or NULL */
    const uint8_t* origin;     /* 16 bytes: what the packed positions are relative to */
    const uint8_t* bones;      /* 8 bytes a vertex: four weights and matrix numbers (with mats) */
    const uint8_t* mat[2];     /* mats[i] matrices of 48 bytes */
    const uint8_t* extra;      /* a loose mesh's own matrix, or NULL */
    uint32_t mats[2], index_n, pos_n, tan_n, bones_n;   /* _n: the streams' bytes */
    uint32_t verts, stride;    /* stride: 12 position | 16 and normal | 20 and tangent */
} edge_seg;
typedef struct edge_geo { const uint8_t* idx; const uint8_t* vtx; uint32_t kept; } edge_geo;   /* kept: indexes to draw */

struct wws_njob;
/* wws_njob.h's line_update: fn on the 128-byte line of ea, at once */
typedef void (*edge_line_update)(struct wws_njob* nj, uint32_t ea, void (*fn)(uint8_t* line, void* arg), void* arg);
typedef struct edge223_ops {
    /* the vertices unpacked, skinned and packed for the GPU, the triangles that can be seen: 1 (the results stay until
     * the thread's next call), 0 = data no mesh has, nothing to draw */
    int (*geometry)(const edge_seg* s, edge_geo* out);
    /* claims the known meshes at the front of the queue whose line is at `line` and draws them from the port's own
     * copies; returns at the first one that is not known, or at the queue's end */
    void (*known)(struct wws_njob* nj, edge_line_update update, uint32_t line);
    /* a segment's draw commands at buf + at .. buf + cur as a native draw list. at: the place's low 7 address bits;
     * len: the place's bytes. Returns the new cur (cur itself: the commands stay) */
    uint32_t (*list)(const uint8_t* desc, uint8_t* buf, uint32_t at, uint32_t cur, uint32_t len);
} edge223_ops;
void edge223_register(const edge223_ops* ops);   /* job223.c; called when the port's module loads */

/* is the packed index data at p (n bytes) whole? count: the segment's indexes. (A header of 8 bytes; a bit per corner: a
 * new vertex or the next of the packed ones; two bits per triangle; the packed numbers.) */
#define EDGE_TRIS  8192u
#define EDGE_FLAGS 4096u
#define EDGE_VALS  8192u
static inline int edge_index_ok(const uint8_t* p, uint32_t n, uint32_t count)
{
    const uint32_t tris = count / 3u;
    if (n < 8u || count % 3u || !tris || tris > EDGE_TRIS) return 0;
    const uint32_t vals = (uint32_t)p[0] << 8 | p[1], flags = (uint32_t)p[4] << 8 | p[5], bits = p[6];
    if (!flags || flags > EDGE_FLAGS || bits > 15u || vals > EDGE_VALS) return 0;
    return 8u + flags + ((2u * tris + 7u) >> 3) + ((vals * bits + 7u) >> 3) <= n;
}
#endif
