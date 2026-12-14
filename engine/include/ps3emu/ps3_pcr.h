/* PC renderer: native draw lists (PS3_PC_RENDER bit 4).
 *
 * A producer of draws that knows what it draws -- today our native job 204 (the render-list builder:
 * natives/spu/job204_native_win.c) -- hands the engine a NATIVE LIST instead of PS3 GPU commands for its draws:
 * per object the state it changes (texture units, constant rows, stencil reference, polygon offset, vertex
 * format, vertex streams) and the draw (index buffer, count). The command block it leaves in the ring holds
 * only a token naming the list, the state the job leaves behind (once per job, so the PS3-side state after the
 * block is what it was), and RETURN. The walker turns the token into one ring record; the draw thread runs the
 * list on the native renderer (engine/libs/video/rsx_pcr_native.inc): objects built once (materials, meshes),
 * per draw only the changed state, the constants and the draw call.
 *
 * Shared by the engine and the game module (one ABI: ps3_module.h PS3_MODULE_IMPORTS rsx_pcr_list_submit).
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PCR_TOKEN_METHOD 0x0100u          /* NV4097 NO_OPERATION, count 2: */
#define PCR_TOKEN_MAGIC  0x5043524Eu      /* data[0] = 'PCRN', data[1] = the list id */

/* Ops, host-order u32 words: header = op << 24 | words that follow. */
enum {
    PCR_OP_REGS  = 1,   /* n, then n x (register byte offset, value): plain register writes, in order */
    PCR_OP_CONST = 2,   /* slot, nvec, then 4 * nvec words: transform constants from slot */
    PCR_OP_DRAW  = 3,   /* index offset (bit 31 clear), index format word (0x10 | location), index count */
    PCR_OP_SKIN  = 4,   /* (m4) pcr_skin pointer (low, high word), its seq: the next PCR_OP_DRAW is skinned on the GPU */
    PCR_OP_MESH  = 5,   /* (m4c) pcr_mesh pointer (low, high), draw key, npal, then npal x 12 palette words (host-order
                         * floats, the pcr_skin row layout): the next PCR_OP_DRAW draws the owned mesh (its indexes and
                         * vertex rows, no guest arrays) skinned on the GPU with this palette */
    PCR_OP_VPROG = 6,   /* (native/gfx) pcr_vprog pointer (low, high word): a prepared transform program lands at its
                         * load slot (inline blocks only) */
    PCR_OP_DRAWX = 7,   /* (native/gfx) prim, first, count, index offset, index format word (~0 = no index array):
                         * a draw of any primitive / from any first element, drawn the engine's way (inline blocks) */
    PCR_OP_IMM   = 8,   /* (native/gfx stage C) pcr_imm pointer (low, high word), its seq: a whole immediate-mode draw
                         * (BEGIN, its vertex attribute words, END) prepared in PC order in the producer's ring */
    PCR_OP_END   = 0xFF /* end of the list */
};

/* The engine copies the ops (host-order words) and returns the list id the token carries (0 = refused: the
 * producer must then write the PS3 commands as before). ndraws: the PCR_OP_DRAW count. Any thread. */
uint32_t rsx_pcr_list_submit(const uint32_t* ops, uint32_t nwords, uint32_t ndraws);
/* (native/lists) the same, the producer hands over its draws {index offset, format, count} too (no second walk of the ops) */
uint32_t rsx_pcr_list_submit_prep(const uint32_t* ops, uint32_t nwords, uint32_t ndraws, const uint32_t (*loc)[3]);

/* (m4, pc-port-design M4) PS3_PC_GPUSKIN: Edge Geometry's skinning on the GPU. The producer (natives/spu/edge223*)
 * keeps the segment's UNSKINNED vertices, bone indexes/weights and matrix palette in a block of its own ring
 * (valid while magic and seq match: the ring is reused after many frames) and puts PCR_OP_SKIN before the draw.
 * The draw's guest arrays still hold the job's own (CPU-skinned) vertices, so a draw that cannot be skinned on the
 * GPU is drawn from them as before. Rows are host-order float4:
 *   palette: npal x 3 rows at pal_off, row r = (m[r][0], m[r][1], m[r][2], translation[r])
 *   vertices: numv x 4 rows at vtx_off: position (xyz, 1), stream A (xyz), stream B (xyz), bones (x = 4 index bytes,
 *             y = 4 weight bytes (/255), as uint bits)
 * key: what the vertex program's skinning prologue does (rsx_vp_apply_skin): bits 0-3 the position's input
 * attribute, 4-7 stream A's attribute (15 = none), 8-11 stream B's, bit 12 A is a normal (cofactor matrix) else
 * a direction (3x3), bit 13 the same for B, bit 14 renormalise A and B, bit 31 set. */
#define PCR_SKIN_MAGIC 0x534B494Eu   /* 'SKIN' */
typedef struct pcr_skin {
    uint32_t magic, seq, numv, npal, key, pal_off, vtx_off, pad;
} pcr_skin;

/* (m4c) PS3_PC_GPUSKIN=4: a segment's mesh owned by the renderer (natives/spu/edge223_lists_native.c): built once
 * from the job's own run (the unskinned vertex rows of its skin block, the indexes it wrote), never
 * changed after publication. vtx: numv x 4 float4 rows as in pcr_skin; idx: nidx big-endian u16 (as the guest's
 * index buffer would hold them).
 * (skin-store, 2026-12-14) It can be freed: refs counts the lists that name it (the producer adds one before the
 * submit, rsx_pcr_lists.c takes it back when the list ran or was dropped), so nothing may keep the pointers past the
 * list. What is made from it is keyed by uid (this mesh) or guid (its vertex rows + indexes, which meshes with the same
 * content share): numbers never used twice, unlike the addresses. */
#define PCR_MESH_MAGIC 0x4D455348u   /* 'MESH' */
typedef struct pcr_mesh {
    uint32_t magic, numv, nidx, key;
    const float* vtx;
    const uint8_t* idx;
    uint64_t uid, guid;
    uint32_t refs, pad;
} pcr_mesh;
/* The producer's mesh memory: a heap of its own on Windows (its frees never hold the lock the main thread's malloc
 * waits for), and how much of it (old != 0: that much; 0: 1/32 of the PC's RAM, 128 MB .. 1 GB; PS3_PC_GPUSKIN_MB=<n>:
 * n, tests). */
void* rsx_pcr_mesh_alloc(size_t bytes);
void rsx_pcr_mesh_free(void* p);
uint64_t rsx_pcr_mesh_budget(uint64_t old);

/* (native/gfx, 2026-12-09) INLINE NATIVE BLOCKS: the game's PPU-side draw submission (engine/libs/game/inf2_gfx.c,
 * PS3_PC_PPU_NATIVE) records its state, constants and draws as ops straight into the command buffer, inside one
 * NO_OPERATION header (non-incrementing, so any reader that does not know the block skips it as a NOP payload):
 *   word 0  header (big-endian, as every FIFO word): 0x40000000 | (2 + n) << 18 | 0x0100 (the count is advisory)
 *   word 1  PCR_INLINE_MAGIC (big-endian)
 *   word 2  S, host-order: bits 0-30 = n, the op words committed; bit 31 = sealed (the walker took the block)
 *   word 3+ n op words, host-order (the ops above; PCR_OP_SKIN / PCR_OP_MESH never appear here)
 * The producer may extend the LAST block of a command buffer in place (nothing written after it, the FIFO put
 * unchanged since the block began): it writes the new ops past the end, then moves S with a compare-and-swap that
 * fails once the walker sealed it (the producer then starts a new block where the sealed one ends). The walker seals
 * S, takes n, and runs the block only when the FIFO put does not fall inside it (cellGcmSys.c). No GCM words exist
 * for these draws: the walker hands the ops over whole (rsx_pcr_inline_run, rsx_pcr_lists.c). */
#define PCR_INLINE_MAGIC  0x50435249u     /* 'PCRI' */
#define PCR_INLINE_MAXOPS 2045u           /* 2 + n data words fit the header's 11-bit count */
#define PCR_INLINE_SEALED 0x80000000u

/* (native/gfx stage B) A PREPARED TRANSFORM PROGRAM: the game's vertex program (its microcode, big-endian in guest
 * memory) converted once to host-order words by the producer (inf2_gfx.c), then never changed and never freed (a
 * program whose guest words change gets a new record). PCR_OP_VPROG hands the record over instead of the 4 * ninst
 * upload-window words a bind wrote every time: the draw thread puts w[] at instruction slot load (the program memory
 * the upload window fills) and leaves the load pointer past it, as the window's auto-increment did. */
#define PCR_VPROG_MAGIC 0x56505247u   /* 'VPRG' */
typedef struct pcr_vprog {
    uint32_t magic, load, ninst, pad;   /* followed by 4 * ninst host-order words */
} pcr_vprog;
#define PCR_VPROG_WORDS(p) ((const uint32_t*)((const pcr_vprog*)(p) + 1))

/* (native/gfx stage C) AN IMMEDIATE-MODE DRAW, whole: the game's BEGIN .. per-vertex attribute setters .. END
 * (light grid, effects, ribbon trails, two passes) captured by the producer (inf2_gfx.c) and written ONCE, in PC
 * order, into its ring as npairs (register byte offset, value) pairs -- the vertex cache invalidates, BEGIN prim,
 * every attribute word, END -- the method order the PS3 words had. Valid while magic and seq match (the ring is
 * reused only after tens of MB of later draws); PCR_OP_IMM names the record. */
#define PCR_IMM_MAGIC 0x494D4D44u   /* 'IMMD' */
typedef struct pcr_imm {
    uint32_t magic, seq, npairs, pad;   /* followed by npairs x (method, value) */
} pcr_imm;
#define PCR_IMM_PAIRS(p) ((const uint32_t*)((const pcr_imm*)(p) + 1))

/* (native/gfx stage D) HOST OP BLOCKS: the transport without the command buffer. The producer writes its ops into
 * a block of the renderer's own pool (host memory) and puts only an ORDERING MARKER in the command buffer:
 *   NO_OPERATION, count 2 (0x00080100), PCR_HBLK_MAGIC, id      (3 words, big-endian as every FIFO word)
 * The block protocol is the inline block's (S = committed op words | sealed; the producer extends the last block
 * while nothing was written after its marker, with a compare-and-swap the walker's seal makes fail), but the ops
 * never pass through guest memory and the decoder reads 3 words per block. A block goes back to the pool when the
 * walker has taken it (done). */
#define PCR_HBLK_MAGIC 0x50435248u   /* 'PCRH' */
#define PCR_HBLK_WORDS 4096u
#define PCR_HBLK_N     2048u
typedef struct pcr_hblk {
    uint32_t S, gen, done, pad;
    uint32_t w[PCR_HBLK_WORDS];
} pcr_hblk;
/* producer: the next free block (S = 0) and its marker id; NULL = none free (the walker is far behind) */
pcr_hblk* rsx_pcr_hblk_get(uint32_t* id);

/* The producer's switch: the engine's PS3_PC_RENDER has bit 4 (read through the same import, so the
 * module needs no getenv of its own for it). */
int rsx_pcr_lists_on(void);
/* GitHub #157 / #162: bit 32 (GPU vertex conversion) is on AND the backend can do it (rsx_pcr_lists.c) */
int rsx_pcr_raw_on(void);

#ifdef __cplusplus
}
#endif
