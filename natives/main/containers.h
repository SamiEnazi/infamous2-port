/* Small container, memory and lookup functions of the game's main thread, as PC code (containers.cpp).
 * main_thread.cpp lists them with their addresses. A bool function may leave a call to the game's own version
 * (false: it has touched nothing). */
#pragma once
#include "game_memory.h"

namespace game {

void hashmap_lookup_quad(ppu_context*);           /* 0065EF90 */
bool insert_bucket_item(ppu_context*);            /* 000CDC40 */
bool binary_search_callback(ppu_context*);        /* 00625868 */
bool ring_buffer_alloc(ppu_context*);             /* 0038ACAC */
bool ring_buffer_fits(const ppu_context*);        /* 0038ACAC has room without waiting (check mode) */
void get_alloc_block_info(ppu_context*);          /* 00484AD4 */
void find_child_by_type_id(ppu_context*);         /* 0030EFF0 */
void list_remove_node(ppu_context*);              /* 0065F0A8 */
void hashmap_find(ppu_context*);                  /* 00671A34 */
void handle_binary_search_insert(ppu_context*);   /* 0033B85C */
void render_list_remove_range(ppu_context*);      /* 0033B614 */
bool memset_impl(ppu_context*);                   /* 00630538 */
bool heap_alloc_slot(ppu_context*);               /* 004E73F8 */
void setHandle(ppu_context*, Addr place, Addr object);  /* a counted place holds another object (or 0): the old one's set at +8 forgets it, the new one's notes it */
void heap_remove_slot(ppu_context*);              /* 004E7568 */
void free_ptr(ppu_context*);                      /* 004CF0A4 */
void get_child_range(ppu_context*);               /* 0038BED4 */
void get_adjacency_link(ppu_context*);            /* 0002C91C */
void bone_index_remap(ppu_context*);              /* 00324310 */
void gcm_command_alloc(ppu_context*);             /* 0038B644 */
bool spu_job2_alloc_entry(ppu_context*);          /* 00351D88 */

}   /* namespace game */
