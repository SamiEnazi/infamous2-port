"""(hitch20) The port's own programs compiled ahead (rsx_glsl_ahead, rsx_shader_spirv.cpp), no game, no GPU: the words
taken from the list equal the words compiled on the spot, whoever asks first, from several threads at once; a program
that cannot compile says why, as before.

    python -I test_glsl_ahead_win.py [--out <dir>]        (PORT_GLSLANG=<dir> in a worktree without deps/)
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402  (the compiler and its environment)

SRC = r"""
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
#include "../rsx_shader_spirv.h"
#include "../vulkan/rsx_vk_passes_glsl.h"
#include "../vulkan/rsx_vk_post_glsl.h"
static const char* const T[] = { kVkSsaoHdFS, kVkSsaoAoFS, kVkSsaoBlurHFS, kVkSsaoBlurVFS, kVkSsaoUp4FS, kVkSsaoUp4sFS, kVkSsaoUpScFS,
    kVkSsaoUpScsFS, kVkPostAoHdFS, kVkPostAo1FS, kVkPostAo2FS, kVkPostAoBlurHFS, kVkPostAoBlurVFS, kVkPostAoUpFS, kVkLfxHdFS,
    kVkLfxAo1FS, kVkLfxAo2FS, kVkLfxBlurHFS, kVkLfxBlurVFS, kVkToneFS, kVkDepthRgba8FS, kVkDepthRgba8DFS, kVkDepthR32FS, kVkLightFS,
    kVkLightCullFS, kVkLightTileFS, kVkLightBoxFS };
enum { N = sizeof T / sizeof T[0] };
static std::atomic<int> bad{0};
static std::vector<u32> one(const char* t, int stage, const char* who)
{
    std::vector<u32> w(65536);
    char log[2048] = "";
    u32 n = 0;
    if (rsx_glsl_to_spirv(t, stage, w.data(), 65536, &n, log, sizeof log) || !n) { printf("%s FAILED: %s\n", who, log); bad++; }
    w.resize(n);
    return w;
}
int main()
{
    typedef std::chrono::steady_clock clk;
    std::vector<std::vector<u32>> ref;
    auto t0 = clk::now();
    for (int i = 0; i < N; i++) ref.push_back(one(T[i], RSX_SHADER_STAGE_FRAGMENT, "on the spot"));
    const double direct = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    static const char broken[] = "#version 450\nvoid main() { nonsense; }\n";
    rsx_glsl_ahead(broken, RSX_SHADER_STAGE_FRAGMENT);
    for (int i = 0; i < N; i++) { rsx_glsl_ahead(T[i], RSX_SHADER_STAGE_FRAGMENT); rsx_glsl_ahead(T[i], RSX_SHADER_STAGE_FRAGMENT); }
    if (rsx_glsl_ahead_ready(T[0], RSX_SHADER_STAGE_FRAGMENT) != 1) { printf("nobody compiles: ready must be 1\n"); bad++; }
    if (rsx_glsl_ahead_start() || rsx_glsl_ahead_start()) { printf("the thread did not start\n"); bad++; }
    std::vector<std::thread> th;
    for (int k = 0; k < 3; k++) th.emplace_back([&, k] {
        for (int i = 0; i < N; i++) {
            const int j = k == 0 ? i : k == 1 ? N - 1 - i : (i * 11 + 5) % N;
            if (one(T[j], RSX_SHADER_STAGE_FRAGMENT, "ahead") != ref[(size_t)j]) { printf("program %d differs\n", j); bad++; }
        } });
    for (auto& t : th) t.join();
    unsigned n = 0, ready = 0;
    unsigned long long hits = 0, waited = 0, own = 0;
    for (int spin = 0; spin < 2000; spin++) {
        rsx_glsl_ahead_stats(&n, &ready, &hits, &waited, &own);
        if (rsx_glsl_ahead_ready(broken, RSX_SHADER_STAGE_FRAGMENT)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    printf("%u on the list (want %d), %u ready, %llu taken, %llu waited for, %llu on the spot\n", n, N + 1, ready, hits, waited, own);
    if (n != N + 1u) bad++;
    char log[2048] = "";
    u32 w[64], c = 0;
    if (!rsx_glsl_to_spirv(broken, RSX_SHADER_STAGE_FRAGMENT, w, 64, &c, log, sizeof log) || !strstr(log, "nonsense")) { printf("the broken one: %s\n", log); bad++; }
    /* a later addition (a setting changed): a second start */
    rsx_glsl_ahead(kVkPassVS, RSX_SHADER_STAGE_VERTEX);
    rsx_glsl_ahead_start();
    one(kVkPassVS, RSX_SHADER_STAGE_VERTEX, "vertex");
    std::vector<u32> buf(65536);
    t0 = clk::now();
    for (int i = 0; i < N; i++) rsx_glsl_to_spirv(T[i], RSX_SHADER_STAGE_FRAGMENT, buf.data(), 65536, &c, log, sizeof log);
    printf("%d programs: %.1f ms on the spot, %.3f ms from the list\n", (int)N, direct,
           std::chrono::duration<double, std::milli>(clk::now() - t0).count());
    /* too small a buffer: refused, not overrun */
    if (!rsx_glsl_to_spirv(T[0], RSX_SHADER_STAGE_FRAGMENT, w, 64, &c, log, sizeof log)) { printf("64 words were enough?\n"); bad++; }
    printf(bad ? "FAILED: %d\n" : "ok\n", bad.load());
    return bad ? 1 : 0;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.normpath(os.path.join(dw.TK, "..", "work", "tmp", "glsl_ahead_test")))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    gl = os.environ.get("PORT_GLSLANG") or next(
        d for d in (os.path.join(r, "deps", "glslang-install") for r in (os.path.join(dw.TK, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", "..")))
        if os.path.isdir(d))
    c = os.path.join(a.out, "glsl_ahead.cpp")
    with open(c, "w", encoding="utf-8") as f:
        f.write(SRC)
    inc = ["-I" + os.path.join(dw.TK, i) for i in dw.INC] + ["-I" + HERE, "-imsvc" + os.path.join(gl, "include")]
    objs = []
    for src in (c, os.path.join(dw.TK, r"libs\video\rsx_shader_spirv.cpp")):
        o = os.path.join(a.out, os.path.basename(src) + ".obj")
        p = subprocess.run([dw.CLANG, "/nologo", "/DWIN32", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "/DNDEBUG", "-MD", "-std:c++20", "/EHsc", "-w",
                            "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"] + inc + ["/Fo" + o, "-c", "--", src],
                           env=dw.ENV, capture_output=True, text=True)
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (src, (p.stdout + p.stderr)[-4000:]))
        objs.append(o)
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib",
                                                 "OSDependent.lib", "SPIRV.lib", "glslang-default-resource-limits.lib")]
    exe = os.path.join(a.out, "glsl_ahead.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/OUT:" + exe] + objs + libs + ["kernel32.lib"], env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    p = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print(p.stdout[-4000:] + p.stderr[-1000:])
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
