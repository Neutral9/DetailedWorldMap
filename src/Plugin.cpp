#include "Making.h"
#include "Menu.h"
#include "Notes.h"
#include "Overlay.h"
#include "Render.h"
#include "Settings.h"
#include "WorldMap.h"

namespace
{
    void SetupLog()
    {
        auto path = logger::log_directory();
        if (!path) return;
        *path /= "DetailedWorldMap.log";
        auto log = std::make_shared<spdlog::logger>("global log", std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true));
        log->set_level(spdlog::level::warn);  // warnings and errors only, unless the detailed log is on (Settings)
        log->flush_on(spdlog::level::warn);
        log->set_pattern("[%H:%M:%S] [%l] %v");
        spdlog::set_default_logger(std::move(log));
        spdlog::flush_every(std::chrono::seconds(3));
    }

    void OnMessage(SKSE::MessagingInterface::Message* a_message)
    {
        if (a_message->type == SKSE::MessagingInterface::kDataLoaded) {
            Render::Prepare();
            Overlay::Prepare();
            Menu::Register();
            WorldMap::Register();
            if (Settings::Get().enabled) Making::Start();
        } else if (a_message->type == SKSE::MessagingInterface::kPostLoadGame || a_message->type == SKSE::MessagingInterface::kNewGame) {
            WorldMap::OnGameLoaded();
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
    SKSE::Init(a_skse);
    SetupLog();
    Settings::Load();
    WorldMap::Install();
    Notes::Register();
    SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
    return true;
}
