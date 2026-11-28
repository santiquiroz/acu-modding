#include "pch.h"

#include "HardcoreMenu.h"

#include "GearStatsTweaks.h"
#include "ACU/ACUGetSingletons.h"
#include "ACU/AvatarGearManager.h"
#include "ACU/CSrvPlayerHealth.h"

namespace
{
void DrawGearSliders(HardcoreSettings& settings, bool& changed)
{
#define DRAW_MULT(name) changed |= ImGui::SliderFloat(#name, &settings.gear.name.mult, 0.0f, 3.0f)
    DRAW_MULT(eagleVisionDuration);
    changed |= ImGui::SliderFloat("meleeArmor mult", &settings.gear.meleeArmor.mult, 0.0f, 3.0f);
    changed |= ImGui::SliderFloat("meleeArmor add", &settings.gear.meleeArmor.add, -1.0f, 1.0f);
    changed |= ImGui::SliderFloat("rangedArmor mult", &settings.gear.rangedArmor.mult, 0.0f, 3.0f);
    changed |= ImGui::SliderFloat("rangedArmor add", &settings.gear.rangedArmor.add, -1.0f, 1.0f);
    DRAW_MULT(restrictedAreaDetectionTime);
    DRAW_MULT(disguiseRadius);
    DRAW_MULT(disguiseAddDuration);
    DRAW_MULT(highProfileNoise);
    DRAW_MULT(lowProfileNoise);
    DRAW_MULT(takedownNoise);
    DRAW_MULT(additionalDamageMelee);
    DRAW_MULT(additionalDamageRanged);
    DRAW_MULT(healing);
    DRAW_MULT(fallingDamage);
    DRAW_MULT(fallingNoise);
    DRAW_MULT(runningNoise);
    DRAW_MULT(eagleVisionRange);
#undef DRAW_MULT
}

void DrawHealthSection(HealthTweaks& settings, bool& changed)
{
    changed |= ImGui::SliderFloat("Fracción de salud máxima", &settings.maxHealthFraction, 0.1f, 1.0f);
    changed |= ImGui::Checkbox("Bloquear regeneración lenta", &settings.blockSlowRegen);
    changed |= ImGui::SliderFloat("Salto mínimo para medicina", &settings.regenMinJumpFraction, 0.01f, 0.5f);
}

void DrawPerceptionSection(PerceptionTweaks& settings, bool& changed)
{
    changed |= ImGui::SliderFloat("Radio de testigos", &settings.witnessRadiusMult, 0.5f, 3.0f);
    changed |= ImGui::SliderFloat("Zona de reacción", &settings.reactionZoneMult, 0.5f, 3.0f);
    changed |= ImGui::SliderFloat("Zona de atracción", &settings.attractionZoneMult, 0.5f, 3.0f);
}

void DrawLiveValues()
{
    AvatarGearManager* gear = AvatarGearManager::GetSingleton();
    if (gear)
    {
        const auto values = GetGearStatValues(gear->gearModifierStats);
        if (ImGui::BeginTable("GearValues", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn("Stat");
            ImGui::TableSetupColumn("Base");
            ImGui::TableSetupColumn("Actual");
            ImGui::TableHeadersRow();
            for (const GearStatValue& value : values)
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(value.name);
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.3f", value.base);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.3f", value.current);
            }
            ImGui::EndTable();
        }
        ImGui::Text("flt_14: %.3f | flt_20: %.3f", gear->gearModifierStats.flt_14, gear->gearModifierStats.flt_20);
    }
    else
    {
        ImGui::TextUnformatted("Stats de equipo no disponibles.");
    }

    CSrvPlayerHealth* health = ACU::GetPlayerHealth();
    if (health)
    {
        ImGui::Text("health/maxHealth: %u / %u", health->health, health->maxHealth);
    }
    else
    {
        ImGui::TextUnformatted("Salud del jugador no disponible.");
    }
}
}

bool DrawHardcoreMenu(HardcoreSettings& settings)
{
    bool changed = ImGui::Checkbox("Activar Hardcore", &settings.enabled);
    if (ImGui::Button("Vanilla"))
    {
        settings = PresetVanilla();
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Realista"))
    {
        settings = PresetRealista();
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Hardcore"))
    {
        settings = PresetHardcore();
        changed = true;
    }

    if (ImGui::CollapsingHeader("Equipo", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawGearSliders(settings, changed);
    }
    if (ImGui::CollapsingHeader("Salud", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawHealthSection(settings.health, changed);
    }
    if (ImGui::CollapsingHeader("Percepción", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawPerceptionSection(settings.perception, changed);
    }
    if (ImGui::Button("Guardar"))
    {
        changed = true;
    }
    if (ImGui::CollapsingHeader("Valores en vivo"))
    {
        DrawLiveValues();
    }
    return changed;
}