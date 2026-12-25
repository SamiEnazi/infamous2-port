// render_sdl.cpp -- Dear ImGui's draw lists on SDL3's 2D renderer. An ImTextureID is an SDL_Texture*.
// ImGui 1.92 bakes its glyphs when they are first used and hands the changed rectangles over as ImTextureData.
#include "render_sdl.h"
#include "imgui.h"
#include <SDL3/SDL.h>
#include <vector>

static SDL_Texture* AsTexture(ImTextureID id) { return (SDL_Texture*)(intptr_t)id; }

void RenderSdl_Init()
{
    ImGuiIO& io = ImGui::GetIO();
    io.BackendRendererName = "sdl_renderer3";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
}

static void Destroy(ImTextureData* t)
{
    if (SDL_Texture* s = AsTexture(t->TexID)) SDL_DestroyTexture(s);
    t->SetTexID(ImTextureID_Invalid);
    t->SetStatus(ImTextureStatus_Destroyed);
}

// the empty places round the letters white as well (ImGui leaves them black): the edge of one that is drawn between two
// pixels is mixed with them
static void Whiten(ImTextureData* t, int x, int y, int w, int h)
{
    for (int row = y; row < y + h; row++)
    {
        Uint8* p = (Uint8*)t->GetPixelsAt(x, row);
        for (int i = 0; i < w; i++) p[i * 4] = p[i * 4 + 1] = p[i * 4 + 2] = 255;
    }
}

static void Update(ImTextureData* t, SDL_Renderer* r)
{
    if (t->Status == ImTextureStatus_WantCreate)
    {
        SDL_Texture* s = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, t->Width, t->Height);
        if (!s) return;
        Whiten(t, 0, 0, t->Width, t->Height);
        SDL_UpdateTexture(s, nullptr, t->GetPixels(), t->GetPitch());
        SDL_SetTextureBlendMode(s, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(s, SDL_SCALEMODE_LINEAR);
        t->SetTexID((ImTextureID)(intptr_t)s);
        t->SetStatus(ImTextureStatus_OK);
    }
    else if (t->Status == ImTextureStatus_WantUpdates)
    {
        for (ImTextureRect& u : t->Updates)
        {
            SDL_Rect rc = { u.x, u.y, u.w, u.h };
            Whiten(t, u.x, u.y, u.w, u.h);
            SDL_UpdateTexture(AsTexture(t->TexID), &rc, t->GetPixelsAt(u.x, u.y), t->GetPitch());
        }
        t->SetStatus(ImTextureStatus_OK);
    }
    else if (t->Status == ImTextureStatus_WantDestroy && t->UnusedFrames > 0)
        Destroy(t);
}

void RenderSdl_Draw(ImDrawData* data, SDL_Renderer* r)
{
    if (data->Textures)
        for (ImTextureData* t : *data->Textures)
            if (t->Status != ImTextureStatus_OK) Update(t, r);

    static std::vector<SDL_FColor> colors;
    for (const ImDrawList* list : data->CmdLists)
    {
        const ImDrawVert* vtx = list->VtxBuffer.Data;
        colors.resize((size_t)list->VtxBuffer.Size);
        for (int i = 0; i < list->VtxBuffer.Size; i++)
        {
            ImU32 c = vtx[i].col;
            colors[i].r = (float)((c >> IM_COL32_R_SHIFT) & 255) / 255.0f;
            colors[i].g = (float)((c >> IM_COL32_G_SHIFT) & 255) / 255.0f;
            colors[i].b = (float)((c >> IM_COL32_B_SHIFT) & 255) / 255.0f;
            colors[i].a = (float)((c >> IM_COL32_A_SHIFT) & 255) / 255.0f;
        }
        for (const ImDrawCmd& cmd : list->CmdBuffer)
        {
            if (cmd.UserCallback || cmd.ElemCount == 0) continue;
            SDL_Rect clip = { (int)cmd.ClipRect.x, (int)cmd.ClipRect.y,
                              (int)(cmd.ClipRect.z - cmd.ClipRect.x), (int)(cmd.ClipRect.w - cmd.ClipRect.y) };
            if (clip.w <= 0 || clip.h <= 0) continue;
            SDL_SetRenderClipRect(r, &clip);
            const ImDrawVert* v = vtx + cmd.VtxOffset;
            SDL_RenderGeometryRaw(r, AsTexture(cmd.GetTexID()), &v->pos.x, (int)sizeof(ImDrawVert),
                                  colors.data() + cmd.VtxOffset, (int)sizeof(SDL_FColor), &v->uv.x, (int)sizeof(ImDrawVert),
                                  list->VtxBuffer.Size - (int)cmd.VtxOffset, list->IdxBuffer.Data + cmd.IdxOffset,
                                  (int)cmd.ElemCount, (int)sizeof(ImDrawIdx));
        }
    }
    SDL_SetRenderClipRect(r, nullptr);
}

void RenderSdl_Reset()
{
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures)
        if (t->TexID != ImTextureID_Invalid)
        {
            SDL_DestroyTexture(AsTexture(t->TexID));
            t->SetTexID(ImTextureID_Invalid);
            t->SetStatus(ImTextureStatus_WantCreate);
        }
}

void RenderSdl_Shutdown()
{
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures)
        if (t->RefCount == 1) Destroy(t);
}
