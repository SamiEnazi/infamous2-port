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
    PCR_OP_END   = 0xFF /* end of the list */
};

/* The engine copies the ops (host-order words) and returns the list id the token carries (0 = refused: the
 * producer must then write the PS3 commands as before). ndraws: the PCR_OP_DRAW count. Any thread. */
uint32_t rsx_pcr_list_submit(const uint32_t* ops, uint32_t nwords, uint32_t ndraws);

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
 * from the job's own run (the unskinned vertex rows of its skin block, the indexes it wrote), never freed, never
 * changed after publication. vtx: numv x 4 float4 rows as in pcr_skin; idx: nidx big-endian u16 (as the guest's
 * index buffer would hold them). */
#define PCR_MESH_MAGIC 0x4D455348u   /* 'MESH' */
typedef struct pcr_mesh {
    uint32_t magic, numv, nidx, key;
    const float* vtx;
    const uint8_t* idx;
} pcr_mesh;

/* The producer's switch: the engine's PS3_PC_RENDER has bit 4 (read through the same import, so the
 * module needs no getenv of its own for it). */
int rsx_pcr_lists_on(void);
/* GitHub #157 / #162: bit 32 (GPU vertex conversion) is on AND the backend can do it (rsx_pcr_lists.c) */
int rsx_pcr_raw_on(void);

#ifdef __cplusplus
}
#endif
