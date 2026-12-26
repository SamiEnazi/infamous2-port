/* stand-ins for the tests that link the draw thread without pc_fp.c and pc_gun_model.c: nobody holds a gun, and the picture is not from his eyes */
#include <stdint.h>
const void* pc_gun_model_grip(int gun) { (void)gun; return 0; }
void     pc_gun_model_draws(const float* cur, const float* prev, float w, const float move[3], uint32_t bones, int where) { (void)cur; (void)prev; (void)w; (void)move; (void)bones; (void)where; }
int      pc_gun_model_belted(const void* m) { (void)m; return 0; }
int      pc_gun_model_drawn(void* o) { (void)o; return 0; }
/* first person (pc_fp.h): not from his eyes here */
volatile int g_pc_fp_body;
volatile uint32_t g_pc_fp_drawn, g_pc_fp_shell;
float    g_pc_fp_moved[3];
int      pc_fp_on(void) { return 0; }
int      pc_fp_rushes(void* o) { (void)o; return 0; }
float    pc_fp_near(void) { return 10.0f; }
const void* pc_fp_pose(const void* ps, uint32_t key) { (void)ps; (void)key; return 0; }
const float* pc_fp_palette(const float* pal, uint32_t n) { (void)pal; (void)n; return 0; }
float    pc_fp_over(const void* ps, const void* m) { (void)ps; (void)m; return 1.0f; }
void     pc_fp_seen_from(const void* ps, const float eye[3]) { (void)ps; (void)eye; }
int      pc_fp_mine(uint32_t row) { (void)row; return 0; }
int      pc_fp_gun_at(uint32_t row) { (void)row; return 0; }
