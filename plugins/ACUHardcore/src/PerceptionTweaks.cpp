#include "pch.h"

#include "PerceptionTweaks.h"

#include "ACU/DangerEvent.h"
#include "ACU/ReactionManager.h"
#include "ACU/ReactionRadiusData.h"

namespace
{
constexpr std::array<DangerEvent::SubType, 235> kDangerSubtypes = {{
#include "PerceptionSubtypes.inc"
}};

struct ReactionState
{
    TrackedValue<float> witnessRadius;
    TrackedValue<float> reactionZoneRadius;
    TrackedValue<float> attractionZoneRadius;
};

std::unordered_map<ReactionRadiusData*, ReactionState> g_states;

void ApplyRadius(float& current, TrackedValue<float>& state, float multiplier)
{
    const float base = ObserveBase(state, current);
    const float value = base * multiplier;
    if (value != current)
    {
        current = value;
    }
    RememberWritten(state, value);
}

void RestoreRadius(float& current, TrackedValue<float>& state)
{
    const float value = RestoreValue(state, current);
    if (value != current)
    {
        current = value;
    }
}

template<typename Action>
std::unordered_set<ReactionRadiusData*> VisitCurrentData(ReactionManager& manager, Action action)
{
    std::unordered_set<ReactionRadiusData*> visited;
    for (DangerEvent::SubType subtype : kDangerSubtypes)
    {
        ReactionRadiusData** value = manager.hashmapReactionRadiusData.Get(subtype);
        if (!value || !*value)
        {
            continue;
        }
        ReactionRadiusData* data = *value;
        if (visited.insert(data).second)
        {
            action(data);
        }
    }
    return visited;
}
}

void ApplyPerceptionTweaks(ReactionManager& manager, const PerceptionTweaks& tweaks)
{
    const auto visited = VisitCurrentData(manager, [&](ReactionRadiusData* data)
    {
        ReactionState& state = g_states[data];
        ApplyRadius(data->flts.WitnessRadius, state.witnessRadius, tweaks.witnessRadiusMult);
        ApplyRadius(data->flts.ReactionZoneRadius, state.reactionZoneRadius, tweaks.reactionZoneMult);
        ApplyRadius(data->flts.AttractionZoneRadius, state.attractionZoneRadius, tweaks.attractionZoneMult);
    });
    for (auto it = g_states.begin(); it != g_states.end();)
    {
        if (!visited.contains(it->first))
        {
            it = g_states.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void RestorePerception(ReactionManager& manager)
{
    VisitCurrentData(manager, [&](ReactionRadiusData* data)
    {
        auto found = g_states.find(data);
        if (found == g_states.end())
        {
            return;
        }
        RestoreRadius(data->flts.WitnessRadius, found->second.witnessRadius);
        RestoreRadius(data->flts.ReactionZoneRadius, found->second.reactionZoneRadius);
        RestoreRadius(data->flts.AttractionZoneRadius, found->second.attractionZoneRadius);
    });
    g_states.clear();
}

void ForgetPerceptionState()
{
    g_states.clear();
}