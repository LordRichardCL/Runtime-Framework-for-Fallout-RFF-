// On-screen status indicator: a small text label in a corner of the HUD
// ("RFF 0.6.0 | OK | Normal | 42 ev/s | test 14/14"), colour-coded by health,
// plus a one-time HUD notification after each load.
//
// Implementation notes:
//  * The label is a plain AS3 TextField added to HUDMenu's root through the
//    Scaleform API: no SWF of our own, no D3D/overlay hooks (so no conflict
//    with ENB, ReShade or HUD mods). If anything fails, the label simply does
//    not appear; nothing else is affected.
//  * All Scaleform access happens in F4SE UI tasks (the thread that owns menus).
//  * No GFx::Value is kept between updates: holding one across a HUD reload
//    would dangle. Each update finds the label by name and recreates it if the
//    HUD movie was rebuilt.

#include "Indicator.h"

#include "rff/Status.h"

#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		namespace GFx = RE::Scaleform::GFx;
		constexpr const char* kFieldName = "RFF_StatusIndicator";
		constexpr double kFieldWidth = 520.0;

		std::unique_ptr<StatusTracker> g_tracker;  // UI thread only
		TaskId g_task = 0;
		std::atomic<bool> g_pending{ false };
		std::atomic<bool> g_createdLogged{ false };
		std::atomic<bool> g_failedLogged{ false };

		const Config::Indicator& Cfg() { return GetRuntime().GetConfig().indicator; }

		double Number(const GFx::Value& v, double fallback)
		{
			return v.IsNumber() ? v.GetNumber() : fallback;
		}

		bool FindField(GFx::Value& root, GFx::Value& out)
		{
			GFx::Value name(kFieldName);
			return root.Invoke("getChildByName", &out, &name, 1) && out.IsObject();
		}

		bool CreateField(GFx::Movie* movie, GFx::Value& root, GFx::Value& out)
		{
			const auto& cfg = Cfg();
			GFx::Value field, format;
			movie->CreateObject(&field, "flash.text.TextField");
			movie->CreateObject(&format, "flash.text.TextFormat");
			if (!field.IsObject() || !format.IsObject()) {
				return false;
			}
			const bool right = cfg.position.find("Right") != std::string::npos;
			const bool bottom = cfg.position.find("Bottom") != std::string::npos;
			const double height = cfg.fontSize * 1.6 + 4.0;

			format.SetMember("font", GFx::Value(cfg.font.c_str()));
			format.SetMember("size", GFx::Value(static_cast<double>(cfg.fontSize)));
			format.SetMember("color", GFx::Value(cfg.colorOk));
			format.SetMember("align", GFx::Value(right ? "right" : "left"));

			field.SetMember("name", GFx::Value(kFieldName));
			field.SetMember("defaultTextFormat", format);
			field.SetMember("embedFonts", GFx::Value(cfg.embedFonts));
			field.SetMember("selectable", GFx::Value(false));
			field.SetMember("mouseEnabled", GFx::Value(false));
			field.SetMember("multiline", GFx::Value(false));
			field.SetMember("wordWrap", GFx::Value(false));
			field.SetMember("width", GFx::Value(kFieldWidth));
			field.SetMember("height", GFx::Value(height));
			field.SetMember("alpha", GFx::Value(static_cast<double>(cfg.opacity)));

			// Position against the stage (HUD movies author at 1280x720 and scale).
			double stageW = 1280.0, stageH = 720.0;
			GFx::Value stage;
			if (root.GetMember("stage", &stage) && stage.IsObject()) {
				GFx::Value w, h;
				stage.GetMember("stageWidth", &w);
				stage.GetMember("stageHeight", &h);
				stageW = Number(w, stageW);
				stageH = Number(h, stageH);
			}
			const double x = right ? stageW - kFieldWidth - cfg.marginX : cfg.marginX;
			const double y = bottom ? stageH - height - cfg.marginY : cfg.marginY;
			field.SetMember("x", GFx::Value(x));
			field.SetMember("y", GFx::Value(y));

			if (!root.Invoke("addChild", nullptr, &field, 1)) {
				return false;
			}
			out = field;
			if (!g_createdLogged.exchange(true)) {
				log::info("Indicator: attached to HUDMenu at {} ({:.0f}, {:.0f}), stage {:.0f}x{:.0f}, font '{}'", cfg.position, x, y,
					stageW, stageH, cfg.font);
			}
			return true;
		}

		void UpdateOnUIThread()
		{
			g_pending = false;
			if (!HasRuntime()) {
				return;
			}
			auto* ui = RE::UI::GetSingleton();
			const auto menu = ui ? ui->GetMenu(RE::HUDMenu::MENU_NAME) : nullptr;
			if (!menu || !menu->uiMovie) {
				return;  // main menu, loading screen: the HUD isn't up yet
			}
			auto* movie = menu->uiMovie.get();
			GFx::Value root;
			if (!movie->GetVariable(&root, "root") || !root.IsObject()) {
				return;
			}
			GFx::Value field;
			if (!FindField(root, field) && !CreateField(movie, root, field)) {
				if (!g_failedLogged.exchange(true)) {
					log::warn("Indicator: could not attach a label to HUDMenu; the load notification still works. "
							  "Try [Indicator] sFont = $MAIN_Font or bEmbedFonts = false");
				}
				return;
			}
			if (!g_tracker) {
				g_tracker = std::make_unique<StatusTracker>(Cfg());
			}
			const auto status = g_tracker->Update(GetRuntime(), Clock::now());
			field.SetMember("textColor", GFx::Value(status.color));
			field.SetMember("text", GFx::Value(status.text.c_str()));
		}
	}

	void StartIndicator()
	{
		if (g_task || !HasRuntime() || !Cfg().enabled) {
			return;
		}
		g_task = GetRuntime().Tasks().SchedulePeriodic(std::chrono::milliseconds(Cfg().updateMs), [](TaskContext&) {
			auto* tasks = F4SE::GetTaskInterface();
			// Never queue more than one update: if the UI is busy we just refresh less often.
			if (tasks && !g_pending.exchange(true)) {
				tasks->AddUITask([] {
					try {
						UpdateOnUIThread();
					} catch (const std::exception& ex) {
						g_pending = false;
						log::error("Indicator: update threw: {}", ex.what());
					}
				});
			}
		}, TaskPriority::Low);
		log::info("Indicator: enabled ({}, every {} ms)", Cfg().position, Cfg().updateMs);
	}

	void NotifyLoaded()
	{
		if (!HasRuntime() || !Cfg().notifyOnLoad) {
			return;
		}
		GetRuntime().RunOnMainThread([] {
			const auto msg = std::format("Runtime Framework {} active ({})", kVersionString, REL::Module::IsNG() ? "Next-Gen" : "1.10.163");
			RE::SendHUDMessage::ShowHUDMessage(msg.c_str(), nullptr, false, false);
		});
	}
}
