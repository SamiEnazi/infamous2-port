"""[aa] A program that reads the targets it draws into, with MSAA (rsx_fp_apply_fbfetch, g_rsx_fbf_ms): the text for 1, 2, 4
and 8 samples, for a target that is never multisampled, and each of them through glslang as the Vulkan backend compiles it.
No game, no GPU.

    python -I test_fbf_ms_win.py [--out <dir>]        (PORT_GLSLANG=<dir> in a worktree without deps/)
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

SRC = r"""
#include <cstdio>
#include <cstring>
#include <string>
#include "@/rsx_shader_spirv.h"
extern "C" {
#include "@/rsx_fp_decompiler.h"
}
static const char* kIn =
    "struct PSInput { float4 position : SV_POSITION; float4 tc3 : TEXCOORD3; };\n"
    "struct PSOutput { float4 t0 : SV_TARGET0; float4 t1 : SV_TARGET1; };\n"
    "Texture2D    rsx_tex[16] : register(t0);\nSamplerState rsx_samp[16] : register(s0);\n"
    "float4 _rsx_inv_w(float4 p) { return (float4)(1.0 / p.w); }\n"
    "PSOutput main(PSInput input) {\n    PSOutput o;\n"
    "    o.t0 = rsx_tex[2].Sample(rsx_samp[2], (((input.tc3 * _rsx_inv_w(input.position))).xyzw).xy);\n"
    "    o.t1 = rsx_tex[3].Sample(rsx_samp[3], (((input.tc3 * _rsx_inv_w(input.position))).xyzw).xy);\n"
    "    return o;\n}\n";
static int bad;
static void want(bool ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "BAD ", what); bad += !ok; }
/* vk_res_fbf_bind's part: the attachments in set 1 */
static std::string bind(std::string s)
{
    for (int k = 0; k < 4; k++) {
        const std::string a = "[[vk::input_attachment_index(" + std::to_string(k) + ")]]";
        const size_t p = s.find(a);
        if (p != std::string::npos) s.insert(p + a.size(), " [[vk::binding(" + std::to_string(k) + ", 1)]]");
    }
    return s;
}
int main()
{
    static char t[65536];
    static u32 w[65536];
    for (int c = 0; c < 6; c++) {
        static const u32 ns[6] = { 0, 2, 4, 8, 2, 16 };
        const int one = c == 0 || c == 4, n = c == 5 ? 8 : (int)ns[c];
        g_rsx_fbf_ms = ns[c];
        u8 att[16] = {0}, sel[16][4];
        for (int u = 0; u < 16; u++) { sel[u][0] = 3; sel[u][1] = 0; sel[u][2] = 1; sel[u][3] = 2; }
        att[2] = 0; att[3] = 1;
        if (c == 4) { att[2] |= RSX_FBF_1X; att[3] |= RSX_FBF_1X; }
        strcpy(t, kIn);
        u32 done = 0;
        printf("-- %u samples%s\n", ns[c], c == 4 ? ", a target that is not multisampled" : "");
        want(rsx_fp_apply_fbfetch(t, sizeof t, 0xCu, att, sel, &done) >= 0 && done == 0xCu, "both units are read from the attachments");
        want((strstr(t, "SubpassInputMS<float4> _rsx_att1;") != NULL) == !one && (strstr(t, "SubpassInput<float4> _rsx_att1;") != NULL) == one, "the attachments' kind");
        int loads = 0;
        for (const char* q = t; (q = strstr(q, "_rsx_att1.SubpassLoad(")) != NULL; q++) loads++;
        want(loads == (one ? 1 : n), "every sample is read once");
        char mean[32];
        snprintf(mean, sizeof mean, ") * %.4f;", 1.0 / n);
        want(one || strstr(t, mean) != NULL, "their mean");
        u32 cnt = 0; char log[4096] = "";
        const int r = rsx_hlsl_to_spirv(bind(t).c_str(), RSX_SHADER_STAGE_FRAGMENT, w, 65536, &cnt, log, sizeof log);
        want(r == 0 && cnt > 20u, "it compiles");
        if (r) printf("%s\n%s\n", log, t);
        int cap_ms = 0, cap_sr = 0;                    /* OpCapability InputAttachment (40), SampleRateShading (35) */
        for (u32 i = 5; i < cnt && (w[i] & 0xFFFFu) == 17u; i += w[i] >> 16) { cap_ms |= w[i + 1] == 40u; cap_sr |= w[i + 1] == 35u; }
        want(cap_ms && !cap_sr, "an input attachment, one run per pixel");
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.environ.get("TEMP", "."), "rsx_fbf_ms_test"))
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    os.makedirs(a.out, exist_ok=True)
    tk = dw.TK
    gl = os.environ.get("PORT_GLSLANG") or next(d for d in (os.path.join(r, "deps", "glslang-install") for r in
                                                (os.path.join(tk, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", ".."))) if os.path.isdir(d))
    vd = os.path.join(tk, "libs", "video")
    src = os.path.join(a.out, "fbf_ms.cpp")
    with open(src, "w", encoding="utf-8") as f:
        f.write(SRC.replace("@/", vd.replace("\\", "/") + "/"))
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include")]
    base = ["/nologo", "/DWIN32", "/D_WINDOWS", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "/DNDEBUG", "-MD", "-w", "/DNOMINMAX"]
    objs = []
    for s, extra in ((src, ["-std:c++20", "/EHsc"]), (os.path.join(vd, "rsx_fp_decompiler.c"), ["/std:c11"]),
                     (os.path.join(vd, "rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])):
        ob = os.path.join(a.out, os.path.basename(s) + ".obj")
        p = subprocess.run([dw.CLANG] + base + extra + inc + ["/Fo" + ob, "-c", "--", s], env=dw.ENV, capture_output=True, text=True)
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (s, (p.stdout + p.stderr)[-5000:]))
        objs.append(ob)
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib", "OSDependent.lib",
                                                 "SPIRV.lib", "glslang-default-resource-limits.lib")]
    exe = os.path.join(a.out, "test_fbf_ms.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/OUT:" + exe] + objs + libs + ["kernel32.lib"], env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    p = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print(p.stdout + p.stderr)
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
