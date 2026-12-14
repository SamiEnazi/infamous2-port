// render_sdl.h -- draws Dear ImGui's draw lists with SDL3's own 2D renderer (SDL_Renderer).
#pragma once
struct ImDrawData;
struct SDL_Renderer;
void RenderSdl_Init();                                          // after ImGui::CreateContext
void RenderSdl_Draw(ImDrawData* data, SDL_Renderer* renderer);  // after ImGui::Render
void RenderSdl_Reset();                                         // the device was lost: every texture is made again
void RenderSdl_Shutdown();
