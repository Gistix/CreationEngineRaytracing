#include "PCH.h"

#include "Menu.h"

#include "Config.h"
#include "Host.h"
#include "Plugin.h"

namespace Standalone::Menu
{
	namespace
	{
		struct Category
		{
			const char* id;
			const char* label;
			const char* icon;
		};

		constexpr Category kCategories[]{
			{ "general", "General", "gear" },
			{ "path_tracing", "Path Tracing", "sun" }
		};

		// One page per feature, each showing these groups of the settings table
		struct Page
		{
			const char* id;
			const char* category;
			const char* label;
			const char* summary;
			const char* icon;
			std::vector<std::string_view> groups;
		};

		const std::vector<Page>& GetPages()
		{
			static const std::vector<Page> pages{
				{ "home", "general", "Home", "Path tracing switch and how it fits into the game", "house", { "general", "gpu-driven-raster", "home-advanced", "debug" } },
				{ "path_tracing", "path_tracing", "General", "Bounces, samples and denoising", "sun", { "path-tracing", "advanced" } },
				{ "material", "path_tracing", "Material", "Surface roughness, metalness and diffuse model", "palette", { "material" } },
				{ "lighting", "path_tracing", "Lighting", "Light strengths", "lightbulb", { "lighting" } },
				{ "hair", "path_tracing", "Hair", "Hair shading", "scissors", { "hair" } },
				{ "subsurface_scattering", "path_tracing", "Subsurface Scattering", "Light spreading under the skin", "user", { "subsurface-scattering" } },
				{ "sharc", "path_tracing", "SHaRC", "Radiance cache", "database", { "sharc" } },
				{ "restir_di", "path_tracing", "ReSTIR DI", "Direct light resampling", "lightbulb", { "restir-di" } },
				{ "restir_gi", "path_tracing", "ReSTIR GI", "Indirect light resampling", "lightbulb", { "restir-gi" } }
			};
			return pages;
		}

		dmui::Client& GetClient()
		{
			// Leaked, DearModdingUI keeps pointers to it until the process ends
			static auto* client = new dmui::Client("creation_engine_raytracing", "Creation Engine Raytracing",
				dmui::Version{ Plugin::VERSION[0], Plugin::VERSION[1] }, "sun");
			return *client;
		}

		void DrawStatus()
		{
			const auto& host = Host::Get();
			dmui::TextStyle style;
			style.tone = host.HasFailed() ? dmui::TextTone::kError : dmui::TextTone::kMuted;
			style.wrapped = true;
			(void)dmui::DrawStyledText(GetClient(), host.GetStatus(), style);
			dmui::ui::Spacing();
		}
	}

	void Register()
	{
		auto& client = GetClient();
		if (!client.Connect()) {
			if (client.HostPresent())
				logger::error("[Standalone] DearModdingUI rejected the connection: {}", DMUI_ResultToString(client.LastResult()));
			else
				logger::info("[Standalone] DearModdingUI is not installed, settings can only be changed in the JSON file");
			return;
		}

		int32_t sortKey = 0;
		for (const auto& [id, label, icon] : kCategories) {
			if (!client.AddCategory({ id, label, sortKey++, icon }))
				logger::error("[Standalone] DearModdingUI rejected the {} category: {}", label, DMUI_ResultToString(client.LastResult()));
		}

		const auto& groups = Config::Get().Groups();
		size_t added = 0;
		for (const auto& info : GetPages()) {
			dmui::SettingsPage page;
			for (const auto id : info.groups) {
				if (const auto group = std::ranges::find(groups, id, &dmui::SettingGroup::id); group != groups.end())
					page.groups.push_back(*group);
			}
			// The page's title already names a group that is alone on it
			if (page.groups.size() == 1)
				page.groups.front().headingMode = dmui::SettingGroup::HeadingMode::kDivider;
			page.actions.showReset = true;

			dmui::PageDescriptor descriptor;
			descriptor.id = info.id;
			descriptor.displayName = info.label;
			descriptor.categoryId = info.category;
			descriptor.summary = info.summary;
			descriptor.sortKey = sortKey++;
			descriptor.kind = DMUI_PAGE_KIND_SETTINGS;
			descriptor.iconName = info.icon;

			const auto handle = client.AddPage(descriptor, [page = std::move(page), showStatus = added == 0]() mutable {
				if (showStatus)
					DrawStatus();
				page.Draw(GetClient());
				if (!Config::Get().SaveEdits())
					(void)GetClient().PostNotification(DMUI_STATUS_SEVERITY_ERROR, "The settings could not be saved.", 4000);
			});

			if (handle)
				++added;
			else
				logger::error("[Standalone] DearModdingUI rejected the {} page: {}", info.label, DMUI_ResultToString(client.LastResult()));
		}
		logger::info("[Standalone] {} settings pages added to DearModdingUI", added);
	}
}
