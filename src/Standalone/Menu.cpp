#include "PCH.h"

#include "Menu.h"

#include "Config.h"
#include "Host.h"
#include "Plugin.h"

namespace Standalone::Menu
{
	namespace
	{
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

		dmui::SettingsPage page;
		page.groups = Config::Get().Groups();
		page.actions.showReset = true;
		page.actions.revert = [] { Config::Get().Load(); };
		page.actions.apply = [] {
			if (!Config::Get().Save())
				(void)GetClient().PostNotification(DMUI_STATUS_SEVERITY_ERROR, "The settings could not be saved.", 4000);
		};
		page.actionTooltips.revert = "Go back to the saved settings";
		page.actionTooltips.apply = [](size_t) { return "Changes apply right away, this keeps them for the next launch"s; };

		dmui::PageDescriptor descriptor;
		descriptor.id = "path_tracing";
		descriptor.displayName = "Path Tracing";
		descriptor.summary = "Path traced lighting";
		descriptor.kind = DMUI_PAGE_KIND_SETTINGS;
		descriptor.iconName = "sun";

		const auto handle = client.AddPage(descriptor, [page = std::move(page)]() mutable {
			DrawStatus();
			page.Draw(GetClient());
		});

		if (handle)
			logger::info("[Standalone] Settings page added to DearModdingUI");
		else
			logger::error("[Standalone] DearModdingUI rejected the settings page: {}", DMUI_ResultToString(client.LastResult()));
	}
}
