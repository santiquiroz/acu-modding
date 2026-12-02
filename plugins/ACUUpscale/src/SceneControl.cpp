#include "pch.h"

#include "SceneControl.h"

#include "PluginRuntime.h"
#include "UpscaleMath.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "ACU/basic_types.h"
#include "ACU/ACUGetSingletons.h"
#include "ACU/Entity.h"
#include "ACU/Human.h"
#include "ACU/TimeOfDayManager.h"
#include "ACU/WeatherControls.h"
#include "ACU_DefineNativeFunction.h"
#include "Common_Plugins/Common_PluginSide.h"

namespace
{
class ActionWeatherWindSelection;
DEFINE_GAME_FUNCTION(ActionWeatherWindSelection__SetWeather_mb, 0x141EC10E0, void, __fastcall,
    (ActionWeatherWindSelection* a1, char a2));
DEFINE_GAME_FUNCTION(TimeOfDayManager__SetCurrentSeason_mb, 0x141E2F660, void, __fastcall,
    (TimeOfDayManager* a1, unsigned int seasonID));
DEFINE_GAME_FUNCTION(Human__Dispatch_HSTE_ResetBehavior, 0x14131A530, char, __fastcall, (Human* a1));

constexpr uint64_t kPollEveryFrames = 30;

uint64_t g_frame = 0;

class Fake_ActionWeatherWindSelection
{
public:
    char pad0[0x40] = {0};
    uint32_t dword_40;
    float flt_44;
    float flt_48;
    float flt_4C;
    float flt_50;
    float flt_54;
    float flt_58;
    float flt_5C;
    float flt_60;
    float flt_64;
    uint8_t byte_68;
    uint8_t byte_69;
    uint8_t byte_6A;
    uint8_t byte_6B;
    uint8_t byte_6C;
    uint8_t byte_6D;
    uint8_t byte_6E;
    uint8_t byte_6F;
    uint8_t byte_70;
    uint8_t byte_71;
    uint8_t byte_72;
    uint8_t byte_73;
    uint8_t byte_74;
    uint8_t byte_75;
    uint8_t byte_76;
    uint8_t byte_77;
    float flt_78;
    float flt_7C;
    float flt_80;
    float flt_84;
    float flt_88;
    uint32_t dword_8C;
};
static_assert(sizeof(Fake_ActionWeatherWindSelection) == 0x90);

void SubmitWeather(Fake_ActionWeatherWindSelection& fake)
{
    ActionWeatherWindSelection__SetWeather_mb(
        reinterpret_cast<ActionWeatherWindSelection*>(&fake), static_cast<char>(1));
}

void ApplyClearWeather()
{
    Fake_ActionWeatherWindSelection fake{};
    fake.dword_40 = 1;
    fake.flt_44 = 0;
    fake.flt_48 = 0;
    fake.flt_4C = 0;
    fake.flt_50 = 10.0f;
    fake.flt_54 = 0;
    fake.flt_58 = 0;
    fake.flt_5C = 0.1f;
    fake.flt_60 = 0;
    fake.flt_64 = 10.000f;
    fake.byte_68 = 1;
    fake.byte_69 = 1;
    fake.byte_6A = 1;
    fake.byte_6B = 1;
    fake.byte_6C = 1;
    fake.byte_6D = 0;
    fake.byte_6E = 1;
    fake.byte_6F = 1;
    fake.byte_70 = 0;
    fake.byte_71 = 0;
    fake.byte_72 = 0;
    fake.byte_73 = 0;
    fake.byte_74 = 0;
    fake.byte_75 = 0;
    fake.byte_76 = 0;
    fake.byte_77 = 0;
    fake.flt_78 = 0;
    fake.flt_7C = 0;
    fake.flt_80 = 0;
    fake.flt_84 = 0;
    fake.flt_88 = 0;
    fake.dword_8C = 1;
    SubmitWeather(fake);
}

void ApplyCloudyWeather()
{
    Fake_ActionWeatherWindSelection fake{};
    fake.dword_40 = 1;
    fake.flt_44 = 0.7179999948f;
    fake.flt_48 = 0.7179999948f;
    fake.flt_4C = 0;
    fake.flt_50 = 10.0f;
    fake.flt_54 = 0;
    fake.flt_58 = 0;
    fake.flt_5C = 0.1f;
    fake.flt_60 = 0.0f;
    fake.flt_64 = 10.0f;
    fake.byte_68 = 1;
    fake.byte_69 = 1;
    fake.byte_6A = 1;
    fake.byte_6B = 1;
    fake.byte_6C = 1;
    fake.byte_6D = 0;
    fake.byte_6E = 1;
    fake.byte_6F = 1;
    fake.byte_70 = 0;
    fake.byte_71 = 0;
    fake.byte_72 = 0;
    fake.byte_73 = 1;
    fake.byte_74 = 1;
    fake.byte_75 = 0;
    fake.byte_76 = 0;
    fake.byte_77 = 0;
    fake.flt_78 = 0.3f;
    fake.flt_7C = 0.81f;
    fake.flt_80 = 0;
    fake.flt_84 = 0.4f;
    fake.flt_88 = 0.2f;
    fake.dword_8C = 1;
    SubmitWeather(fake);
}

void ApplyLightRainWeather()
{
    Fake_ActionWeatherWindSelection fake{};
    fake.dword_40 = 1;
    fake.flt_44 = 0.850f;
    fake.flt_48 = 0.850f;
    fake.flt_4C = 0;
    fake.flt_50 = 10.0f;
    fake.flt_54 = 0.600f;
    fake.flt_58 = 0.800f;
    fake.flt_5C = 0.350f;
    fake.flt_60 = 0.0f;
    fake.flt_64 = 10.0f;
    fake.byte_68 = 1;
    fake.byte_69 = 1;
    fake.byte_6A = 1;
    fake.byte_6B = 1;
    fake.byte_6C = 1;
    fake.byte_6D = 1;
    fake.byte_6E = 1;
    fake.byte_6F = 1;
    fake.byte_70 = 0;
    fake.byte_71 = 0;
    fake.byte_72 = 0;
    fake.byte_73 = 0;
    fake.byte_74 = 0;
    fake.byte_75 = 0;
    fake.byte_76 = 0;
    fake.byte_77 = 0;
    fake.flt_78 = 0;
    fake.flt_7C = 0;
    fake.flt_80 = 0;
    fake.flt_84 = 0;
    fake.flt_88 = 0;
    fake.dword_8C = 0;
    SubmitWeather(fake);
}

void ApplyHeavyRainWeather()
{
    Fake_ActionWeatherWindSelection fake{};
    fake.dword_40 = 1;
    fake.flt_44 = 1.0f;
    fake.flt_48 = 1.0f;
    fake.flt_4C = 0;
    fake.flt_50 = 10.0f;
    fake.flt_54 = 0.8f;
    fake.flt_58 = 1.0f;
    fake.flt_5C = 0.350f;
    fake.flt_60 = 0.0f;
    fake.flt_64 = 1.0f;
    fake.byte_68 = 1;
    fake.byte_69 = 1;
    fake.byte_6A = 1;
    fake.byte_6B = 1;
    fake.byte_6C = 1;
    fake.byte_6D = 1;
    fake.byte_6E = 1;
    fake.byte_6F = 1;
    fake.byte_70 = 1;
    fake.byte_71 = 0;
    fake.byte_72 = 0;
    fake.byte_73 = 0;
    fake.byte_74 = 0;
    fake.byte_75 = 0;
    fake.byte_76 = 0;
    fake.byte_77 = 0;
    fake.flt_78 = 0;
    fake.flt_7C = 1.0f;
    fake.flt_80 = 0;
    fake.flt_84 = 20.0f;
    fake.flt_88 = 0;
    fake.dword_8C = 0;
    SubmitWeather(fake);
}

void ApplyFreeWeather()
{
    WeatherControls& weather = WeatherControls::GetSingleton();
    weather.semaphoreMb_dontRerandomizeCloudiness = 0;
    weather.semaphoreMb_freezeWind = 0;
    weather.int70_needsToBeLe0ForRain = 0;
    weather.semaphoreMb_groundWetness = 0;
}

std::optional<unsigned long long> CurrentSeasonHandle()
{
    TimeOfDayManager* manager = TimeOfDayManager::GetSingleton();
    if (manager == nullptr || manager->shared_currentSeason == nullptr)
    {
        return std::nullopt;
    }
    return manager->shared_currentSeason->handle;
}

std::string FormatSeason(std::optional<unsigned long long> handle)
{
    if (!handle)
    {
        return "none";
    }
    std::ostringstream text;
    text << "0x" << std::hex << *handle;
    return text.str();
}

std::string FormatVec(float x, float y, float z)
{
    std::ostringstream text;
    text << std::fixed << std::setprecision(2) << x << " " << y << " " << z;
    return text.str();
}

void RunPos()
{
    Entity* player = ACU::GetPlayer();
    if (player == nullptr)
    {
        Log("scene: pos skipped: player null");
        return;
    }
    const Vector3f& position = player->GetPosition();
    Log("scene: pos " + FormatVec(position.x, position.y, position.z) + " season "
        + FormatSeason(CurrentSeasonHandle()));
}

void RunTimeOfDay(const SceneCommand& command)
{
    TimeOfDayManager* manager = TimeOfDayManager::GetSingleton();
    if (manager == nullptr)
    {
        Log("scene: tod skipped: TimeOfDayManager null");
        return;
    }
    const std::optional<unsigned long long> before = CurrentSeasonHandle();
    TimeOfDayManager__SetCurrentSeason_mb(manager, command.seasonId);
    Log("scene: tod " + std::to_string(command.seasonId) + " season " + FormatSeason(before) + " -> "
        + FormatSeason(CurrentSeasonHandle()));
}

void RunWeather(const SceneCommand& command)
{
    if (command.weather == "clear")
    {
        ApplyClearWeather();
    }
    else if (command.weather == "cloudy")
    {
        ApplyCloudyWeather();
    }
    else if (command.weather == "lightrain")
    {
        ApplyLightRainWeather();
    }
    else if (command.weather == "heavyrain")
    {
        ApplyHeavyRainWeather();
    }
    else
    {
        ApplyFreeWeather();
    }
    Log("scene: weather " + command.weather);
}

void RunTeleport(const SceneCommand& command)
{
    Entity* player = ACU::GetPlayer();
    if (player == nullptr)
    {
        Log("scene: teleport skipped: player null");
        return;
    }
    Human* human = Human::GetForPlayer();
    if (human == nullptr)
    {
        Log("scene: teleport skipped: Human null");
        return;
    }
    Vector3f& position = player->GetPosition();
    const std::string from = FormatVec(position.x, position.y, position.z);
    if (command.verb == SceneVerb::Move)
    {
        position.x += command.xyz[0];
        position.y += command.xyz[1];
        position.z += command.xyz[2];
    }
    else
    {
        position.x = command.xyz[0];
        position.y = command.xyz[1];
        position.z = command.xyz[2];
    }
    Human__Dispatch_HSTE_ResetBehavior(human);
    Log("scene: teleport " + FormatVec(position.x, position.y, position.z) + " (from " + from + ")");
}

void RunCommand(const SceneCommand& command)
{
    switch (command.verb)
    {
    case SceneVerb::Pos:
        RunPos();
        break;
    case SceneVerb::TimeOfDay:
        RunTimeOfDay(command);
        break;
    case SceneVerb::Weather:
        RunWeather(command);
        break;
    case SceneVerb::Teleport:
    case SceneVerb::Move:
        RunTeleport(command);
        break;
    }
}

bool IsSkippedLine(const std::string& line)
{
    for (char value : line)
    {
        if (value == ' ' || value == '\t' || value == '\r' || value == '\n')
        {
            continue;
        }
        return value == '#';
    }
    return true;
}

void RunLine(const std::string& line)
{
    if (IsSkippedLine(line))
    {
        return;
    }
    const std::optional<SceneCommand> command = ParseSceneCommand(line);
    if (!command)
    {
        Log("scene: bad command '" + line + "'");
        return;
    }
    RunCommand(*command);
}

std::optional<std::vector<std::string>> TakeSceneLines()
{
    const std::filesystem::path path = AbsolutePathInThisDLLDirectory("ACUUpscale-scene.txt");
    std::error_code error;
    if (!std::filesystem::exists(path, error))
    {
        return std::nullopt;
    }
    std::vector<std::string> lines;
    {
        // Windows refuses to delete a file that is still open, and the commands would then run again.
        std::ifstream file(path);
        std::string line;
        while (std::getline(file, line))
        {
            lines.push_back(line);
        }
    }
    std::filesystem::remove(path, error);
    return lines;
}
}

namespace SceneControl
{
void Tick()
{
    ++g_frame;
    if (g_frame % kPollEveryFrames != 0)
    {
        return;
    }
    const std::optional<std::vector<std::string>> lines = TakeSceneLines();
    if (!lines)
    {
        return;
    }
    for (const std::string& line : *lines)
    {
        RunLine(line);
    }
}
}
