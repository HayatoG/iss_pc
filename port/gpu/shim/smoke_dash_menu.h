// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "imgui.h"
#include "overlay_design.h"
#include "tlg_settings.h"
#include <string>
#ifndef TLG_OVERLAY_PREVIEW
#include "../../src/iss_smoke_dash_api.h"
#endif
namespace SmokeDashMenu {

// Classic renderer (no Mods page): the built-in Unlimited Smoke Dash toggle in Controls, available even when the
// optional XML catalogue is absent.
inline void Draw(bool portuguese){
    static std::string smoke_error;
#ifdef TLG_OVERLAY_PREVIEW
    const int status=1;
    bool on=TlgSettings::Get().iss_unlimited_smoke_dash.load();
#else
    const int status=runtime_smoke_dash_status();
    bool on=status==2;
#endif
    ImGui::Spacing();
    ImGui::BeginDisabled(status==0);
    if(ImGui::Checkbox(portuguese?"Investida de fumaça ilimitada":"Unlimited Smoke Dash",&on)){
        if(TlgSettings::SaveUnlimitedSmokeDash(on)){
#ifndef TLG_OVERLAY_PREVIEW
            runtime_smoke_dash_set_enabled(on);
#endif
            smoke_error.clear();
        }else smoke_error=portuguese?"Não foi possível salvar. A opção não foi alterada.":"Could not save. The option was not changed.";
    }
    if(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))ImGui::SetTooltip("%s",status==0
        ?(portuguese?"Precisa de inFAMOUS Second Son 1.07 e dos ganchos de jogo verificados. Consulte o registro de inicialização.":"Needs inFAMOUS Second Son 1.07 and verified gameplay hooks. See the startup log.")
        :(portuguese?"Investidas de fumaça ilimitadas no ar; segure o botão de investida para continuar como fumaça. O comportamento original volta ao desativar."
                    :"Unlimited Smoke Dashes in the air; hold the dash button to keep travelling as Smoke. Original behaviour returns when disabled."));
    ImGui::EndDisabled();
    if(!smoke_error.empty())ImGui::TextWrapped("%s",smoke_error.c_str());
}

}
