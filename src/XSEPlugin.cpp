#include "Scene.h"
#include "Renderer.h"
#include "Util.h"
#include "Plugin.h"
#include "AgilitySDK.h"

#if defined(SKYRIM)
#include "Standalone/Skyrim/Host.h"
#elif defined(FALLOUT4)
#include "Standalone/Fallout4/Host.h"
#endif

#define DLLEXPORT __declspec(dllexport)

std::list<std::string> errors;

bool Load();

#if defined(SKYRIM)
void InitializeLog([[maybe_unused]] spdlog::level::level_enum a_level = spdlog::level::info)
{
#ifndef NDEBUG
	auto sink = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#else
	auto path = logger::log_directory();

	*path /= std::format("{}.log"sv, Plugin::NAME);
	auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
#endif

#ifndef NDEBUG
	const auto level = spdlog::level::trace;
#else
	const auto level = a_level;
#endif

	auto log = std::make_shared<spdlog::logger>("global log"s, std::move(sink));
	log->set_level(level);
	log->flush_on(spdlog::level::info);
	spdlog::set_default_logger(std::move(log));
	spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] [%t] [%s:%#] %v");
}
#endif

void MessageHandler(CESE::MessagingInterface::Message* message)
{
#if defined(SKYRIM)
	static constexpr uint32_t CESE_MessagingInterface_Loaded = CESE::MessagingInterface::kDataLoaded;
#elif defined(FALLOUT4)
	static constexpr uint32_t CESE_MessagingInterface_Loaded = CESE::MessagingInterface::kGameLoaded;
#endif

	switch (message->type) {
	case CESE::MessagingInterface::kPostPostLoad:
	{
		if (errors.empty()) {
			Scene::GetSingleton()->PostPostLoad();
#if defined(SKYRIM)
			if (!Scene::GetSingleton()->m_HasCommunityShaders)
				Standalone::Host::Get().Install();
#elif defined(FALLOUT4)
			Standalone::Host::Get().Install();
#endif
		}

		break;
	}
	case CESE_MessagingInterface_Loaded:
	{
		for (auto it = errors.begin(); it != errors.end(); ++it) {
			auto& errorMessage = *it;

#if defined(SKYRIM)			
			RE::DebugMessageBox(std::format("Creation Engine Raytracing\n{}, will disable all hooks and features", errorMessage).c_str());
#elif defined(FALLOUT4)
			auto okText = RE::GameSettingCollection::GetSingleton()->GetSetting("sOk")->GetString();
			RE::MessageMenuManager::GetSingleton()->Create(std::format("{}, will disable all hooks and features", errorMessage).c_str(), "Creation Engine Raytracing Error", nullptr, RE::WARNING_TYPES::kPlugins, okText.data());
#endif
		}

		if (errors.empty()) {
			Scene::GetSingleton()->DataLoaded();
#if defined(SKYRIM)
			Standalone::Host::Get().OnDataLoaded();
#endif
		}

		break;
	}
	}
}

bool Load()
{
	auto messaging = CESE::GetMessagingInterface();
	messaging->RegisterListener(MessageHandler);

	auto* scene = Scene::GetSingleton();

	auto log = spdlog::default_logger();
	log->set_level(scene->GetLogLevel());

#if defined(SKYRIM)
	const std::array requiredDLLs = {
		PLUGIN_FOLDER_W L"/EngineFixes.dll",
		PLUGIN_FOLDER_W L"/CrashLogger.dll"
	};

	for (const auto dll : requiredDLLs) {
		if (!LoadLibraryW(dll)) {
			auto errorMessage = std::format("Required DLL {} was missing", stl::utf16_to_utf8(dll).value_or("<unicode conversion error>"s));
			logger::error("{}", errorMessage);
			errors.push_back(errorMessage);
		}
	}

	scene->m_HasCommunityShaders = LoadLibraryW(PLUGIN_FOLDER_W L"/CommunityShaders.dll") != nullptr;
	if (!scene->m_HasCommunityShaders)
		logger::info("Community Shaders isn't installed, using the game's own light data");
#endif

	if (errors.empty()) {
		scene->Load();
	}

	return true;
}

#if defined(SKYRIM)
SKSE_PLUGIN_LOAD(const SKSE::LoadInterface* a_skse)
{
#ifndef NDEBUG
	while (!REX::W32::IsDebuggerPresent()) {};
#endif
	InitializeLog();
	logger::info("Loaded {} {}", Plugin::NAME, Plugin::VERSION.string());
	AgilitySDK::Initialize();
	SKSE::Init(a_skse, { .trampoline = true, .trampolineSize = 128 });
	return Load();
}

SKSE_PLUGIN_VERSION = []() noexcept {
	SKSE::PluginVersionData v;
	v.PluginName(Plugin::NAME.data());
	v.PluginVersion(Plugin::VERSION);
	v.UsesAddressLibrary();
	v.UsesNoStructs();
	return v;
}();

SKSE_PLUGIN_QUERY(const SKSE::QueryInterface*, SKSE::PluginInfo* pluginInfo)
{
	pluginInfo->name = SKSEPlugin_Version.pluginName;
	pluginInfo->infoVersion = SKSE::PluginInfo::kVersion;
	pluginInfo->version = SKSEPlugin_Version.pluginVersion;
	return true;
}

#elif defined(FALLOUT4)
extern "C" DLLEXPORT bool F4SEAPI F4SEPlugin_Load(const F4SE::LoadInterface* a_f4se, [[maybe_unused]] bool a_isEditor)
{
#ifndef NDEBUG
	while (!REX::W32::IsDebuggerPresent()) {};
#endif
	// Creates the log file; must come first, the save folder name in its path is unknown until then
	F4SE::Init(a_f4se, { .trampoline = true, .trampolineSize = 128 });
	AgilitySDK::Initialize();
	return Load();
}

extern "C" DLLEXPORT constinit auto F4SEPlugin_Version = []() noexcept {
	F4SE::PluginVersionData v{};
	v.PluginName(Plugin::NAME);
	v.PluginVersion(Plugin::VERSION);
	v.AuthorName("Unknown");
	v.UsesAddressLibrary(true);
	v.UsesAddressLibraryNG(true);
	v.UsesAddressLibraryAE(true);
	v.HasNoStructUse(true);
	return v;
	}();

extern "C" DLLEXPORT bool F4SEAPI F4SEPlugin_Query(const F4SE::QueryInterface*, F4SE::PluginInfo* pluginInfo)
{
	pluginInfo->name = F4SEPlugin_Version.pluginName;
	pluginInfo->infoVersion = F4SE::PluginInfo::kVersion;
	pluginInfo->version = F4SEPlugin_Version.pluginVersion;
	return true;
}
#endif
