#pragma once
#include "imgui.h"
namespace TlgPowerArt {
// Overlay thread, every frame while the Second Son Power Wheel is supported and enabled: starts the off-thread
// artwork preparation once, registers one prepared texture per frame, then releases the uploaded CPU copies.
// Starts the off-thread preparation once (no ImGui use; safe before the overlay decides to draw).
void Prepare();
// True while prepared textures still have to be registered or their CPU copies released (keeps the overlay drawing).
bool Pending();
void Update();
void Draw(ImDrawList *draw,ImVec2 center,float side,int choice,float dt,double time,float glow);
}
