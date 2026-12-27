#include "Panels/RenderingDiagnosticsPanel.h"

#include "Client/SceneViewport.h"
#include "Engine/EngineGlobals.h"
#include "Framework/TabLayout.h"
#include "MonaImGui.h"
#include "Panels/SceneViewportPanel.h"
#include "RDG/RDGDiagnostics.h"
#include "Viewport/ViewportPresentation.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "Misc/StringHelper.h"
#include "Panels/MRenderingDiagnostics.h"
#include "Settings/EditorSettings.h"

namespace Durin::LevelEditor
{
	using namespace Diagnostics;

	namespace
	{
		auto DrawValueRow(const char* Label, std::string_view Value,
			const char* Tooltip = nullptr) -> void
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextDisabled("%s", Label);
			if (Tooltip != nullptr && ImGui::IsItemHovered())
				ImGui::SetTooltip("%s", Tooltip);
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(Value.data(), Value.data() + Value.size());
		}

		auto DrawMetricTableBegin(const char* Id) -> bool
		{
			if (!ImGui::BeginTable(Id, 2,
				ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH
				| ImGuiTableFlags_SizingStretchProp)) return false;
			const float AvailableWidth = ImGui::GetContentRegionAvail().x;
			const float ValueWidth = std::clamp(
				AvailableWidth * 0.36f,
				MonaImGui::ScaleUI(180.0f),
				MonaImGui::ScaleUI(360.0f));
			ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed,
				ValueWidth);
			return true;
		}

		auto ContainsCaseInsensitive(
			std::string_view Text, std::string_view Filter) -> bool
		{
			return StringUtils::ContainsInsensitive(Text, Filter);
		}

		auto DrawReport(const Diagnostics::FMetrics& Rows) -> void
		{
			bool Table = false;
			for (const auto& Row : Rows)
			{
				if (Row.Value.empty())
				{
					if (Table) ImGui::EndTable();
					Table = false;
					ImGui::SeparatorText(Row.Label.c_str());
					continue;
				}
				if (!Table) Table = DrawMetricTableBegin(Row.Label.c_str());
				if (Table) DrawValueRow(Row.Label.c_str(), Row.Value, Row.Hint);
			}
			if (Table) ImGui::EndTable();
		}
	} // namespace

	FRenderingDiagnosticsPanel::FRenderingDiagnosticsPanel(
		FSceneViewportPanel& InViewportPanel)
		: ILevelEditorPanel(false)
		, ViewportPanel(InViewportPanel)
	{
	}

	auto FRenderingDiagnosticsPanel::Content() -> std::shared_ptr<MWidget>
	{
		if (!Retained) Retained = std::make_shared<FMonaRenderingDiagnostics>();
		return Retained->Build();
	}

	auto FRenderingDiagnosticsPanel::UpdateRetained() -> void
	{
		if (!Retained || !Retained->IsVisible()) return;
		const auto Graph = ViewportPanel.GetRenderGraphSnapshot();
		if (State.Update(Graph.Revision, Graph.bAvailable, Retained->TakeCaptureRequest()))
			ViewportPanel.RequestRenderGraphCapture();
		Retained->Refresh(ViewportPanel.RequestRenderStatisticsSnapshot(), GetStableEditorFrameTiming(),
			Graph, State.Pending, ViewportPanel.IsRetainedRendering());
	}

	auto FRenderingDiagnosticsPanel::Draw(FLevelEditorContext&) -> void
	{
		ImGui::SetNextWindowSize(
			ImVec2(MonaImGui::ScaleUI(980.0f), MonaImGui::ScaleUI(700.0f)),
			ImGuiCond_FirstUseEver);
		if (!TabLayout::BeginDockablePanel(
			Workspace::Type, "Rendering Diagnostics", "RenderingDiagnostics",
			GetOpenPtr()))
		{
			ImGui::End();
			return;
		}

		const FSceneViewportStatisticsSnapshot Statistics =
			ViewportPanel.RequestRenderStatisticsSnapshot();
		const FSceneViewportRenderGraphSnapshot Graph =
			ViewportPanel.GetRenderGraphSnapshot();
		if (State.Revision != Graph.Revision) SelectedPass = -1;
		const bool bHasCapture = Graph.bAvailable && Graph.Capture != nullptr;
		const bool Requested = ImGui::Button(State.Pending ? "Capture pending" : "Capture next frame");
		if (State.Update(Graph.Revision, bHasCapture, Requested)) ViewportPanel.RequestRenderGraphCapture();
		const char* CaptureStatus = bHasCapture
			? "Captured frame graph"
			: State.Pending ? "Waiting for the next rendered frame..."
				: "Frame graph unavailable";
		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
			ImGui::GetWindowContentRegionMax().x
				- ImGui::CalcTextSize(CaptureStatus).x));
		if (bHasCapture)
			ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.45f, 1.0f), "%s",
				CaptureStatus);
		else if (State.Pending)
			ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.2f, 1.0f), "%s",
				CaptureStatus);
		else
			ImGui::TextDisabled("%s", CaptureStatus);

		const FRDGCapture* Capture = bHasCapture
			? Graph.Capture.get() : nullptr;
		if (MonaImGui::BeginContentTabBar("RenderingDiagnosticsTabs"))
		{
			if (ImGui::BeginTabItem("Overview"))
			{
				if (ImGui::SmallButton("Display Settings..."))
					FEditorSettingsRegistry::Get().RequestOpen("editor.display");
				DrawReport(Diagnostics::Overview(Statistics, GetStableEditorFrameTiming(), Capture));
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Scene"))
			{
				DrawReport(Diagnostics::Scene(Statistics));
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Render Graph"))
			{
				if (Capture) ImGui::TextUnformatted(Diagnostics::InstanceCounts(Graph).c_str());
				DrawRenderGraph(Capture);
				ImGui::EndTabItem();
			}
			MonaImGui::EndContentTabBar();
		}
		ImGui::End();
	}

	auto FRenderingDiagnosticsPanel::DrawRenderGraph(
		const FRDGCapture* Capture) -> void
	{
		ImGui::Spacing();
		if (Capture == nullptr)
		{
			ImGui::TextDisabled("Waiting for an explicit frame capture.");
			return;
		}

		const MonaImGui::FUIStyleMetrics Metrics = MonaImGui::GetUIStyleMetrics();
		const float AvailableWidth = ImGui::GetContentRegionAvail().x;
		const float MinimumSidebarWidth = MonaImGui::ScaleUI(220.0f);
		const float MinimumCanvasWidth = MonaImGui::ScaleUI(360.0f);
		const float PaneWidth = std::max(
			0.0f, AvailableWidth - Metrics.SplitterThickness);
		const float ListWidth = std::clamp(
			PaneWidth * RenderGraphSidebarRatio,
			std::min(MinimumSidebarWidth, PaneWidth),
			std::max(std::min(MinimumSidebarWidth, PaneWidth),
				PaneWidth - MinimumCanvasWidth));

		ImGui::SetNextItemWidth(ListWidth);
		ImGui::InputTextWithHint("##RenderGraphPassFilter", "Filter passes...",
			PassFilter.data(), PassFilter.size());
		ImGui::SameLine();
		ImGui::Checkbox("Focus dependencies", &bFocusDependencies);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("When a pass is selected or hovered, hide unrelated edges.");
		ImGui::SameLine();
		ImGui::TextDisabled("%zu passes  |  %zu resources  |  %zu dependencies",
			Capture->Passes.size(), Capture->Resources.size(),
			Capture->Dependencies.size());

		const float GraphHeight = std::max(MonaImGui::ScaleUI(330.0f),
			ImGui::GetContentRegionAvail().y * 0.62f);
		if (ImGui::BeginChild("RenderGraphPassList", ImVec2(ListWidth, GraphHeight),
			ImGuiChildFlags_Borders))
		{
			for (size_t Index = 0; Index < Capture->Passes.size(); ++Index)
			{
				const FRDGPassCapture& Pass = Capture->Passes[Index];
				if (!ContainsCaseInsensitive(Pass.Name, PassFilter.data())) continue;
				ImGui::PushID(static_cast<int>(Index));
				if (ImGui::Selectable(Pass.Name.c_str(),
					SelectedPass == static_cast<int32>(Index)))
					SelectedPass = static_cast<int32>(Index);
				ImGui::TextDisabled("%s  |  T %u  B %u", PassTypeLabel(Pass.Type),
					Pass.TextureTransitions, Pass.BufferTransitions);
				ImGui::PopID();
			}
			if (SelectedPass >= 0
				&& static_cast<size_t>(SelectedPass) < Capture->Passes.size())
			{
				const FRDGPassCapture& Pass = Capture->Passes[SelectedPass];
				ImGui::SeparatorText("Selected pass");
				ImGui::TextWrapped("%s", Pass.Name.c_str());
				ImGui::TextDisabled("Declaration %u | %s",
					Pass.DeclarationIndex, PassTypeLabel(Pass.Type));
				const auto DrawUse = [&](const auto& Use, const std::string& Path) {
					if (Use.ResourceId >= Capture->Resources.size()) return;
					const auto& Resource = Capture->Resources[Use.ResourceId];
					ImGui::BulletText("%s | %s", UseLabel(Use.Use), Resource.Name.c_str());
					ImGui::TextWrapped("%s", DescribeUse(Use, Resource).c_str());
					if (!Path.empty()) ImGui::TextWrapped("%s", Path.c_str());
				};
				for (const auto& Field : Capture->Parameters)
					if (Field.PassDeclarationIndex == Pass.DeclarationIndex && Field.bPresent)
						DrawUse(Field, Field.FieldPath);
			}
		}
		ImGui::EndChild();
		ImGui::SameLine(0.0f, 0.0f);
		MonaImGui::DrawSplitter("RenderGraphSidebarSplitter",
			MonaImGui::EUISplitterAxis::X, GraphHeight, PaneWidth,
			MinimumSidebarWidth, MinimumCanvasWidth, RenderGraphSidebarRatio);
		ImGui::SameLine(0.0f, 0.0f);

		if (ImGui::BeginChild("RenderGraphCanvas", ImVec2(0.0f, GraphHeight),
			ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar))
		{
			constexpr float CanvasWidth = 760.0f;
			const float NodeWidth = MonaImGui::ScaleUI(190.0f);
			const float NodeHeight = MonaImGui::ScaleUI(48.0f);
			const float RowStep = MonaImGui::ScaleUI(70.0f);
			const float HeaderHeight = MonaImGui::ScaleUI(30.0f);
			const ImVec2 Origin = ImGui::GetCursorScreenPos();
			const std::string_view Filter(PassFilter.data());
			const FPassFilter Projection(*Capture, Filter);
			const auto& bVisible = Projection.Visible;
			const auto& bFilterMatch = Projection.Matches;
			const auto& VisiblePasses = Projection.Passes;
			const auto& VisibleRows = Projection.Rows;
			auto FindPass = [&](uint32 Declaration) { return Projection.Find(Declaration); };
			const float CanvasHeight = std::max(GraphHeight - MonaImGui::ScaleUI(20.0f),
				HeaderHeight + RowStep * static_cast<float>(VisiblePasses.size()));
			ImGui::InvisibleButton("RenderGraphCanvasSurface",
				ImVec2(MonaImGui::ScaleUI(CanvasWidth), CanvasHeight));
			ImDrawList* DrawList = ImGui::GetWindowDrawList();
			const std::array<const char*, 3> LaneNames{"Graphics", "Compute", "Copy"};
			const float LaneStep = MonaImGui::ScaleUI(245.0f);
			for (size_t Lane = 0; Lane < LaneNames.size(); ++Lane)
			{
				const float X = Origin.x + MonaImGui::ScaleUI(15.0f)
					+ LaneStep * static_cast<float>(Lane);
				DrawList->AddText(ImVec2(X, Origin.y),
					ImGui::GetColorU32(ImGuiCol_TextDisabled), LaneNames[Lane]);
			}

			auto LaneOf = [](ERDGPassType Type) -> uint32 {
				return Type == ERDGPassType::Compute ? 1u
					: Type == ERDGPassType::Copy ? 2u : 0u;
			};
			auto NodeMin = [&](size_t Index) -> ImVec2 {
				return ImVec2(
					Origin.x + MonaImGui::ScaleUI(15.0f)
						+ LaneStep * LaneOf(Capture->Passes[Index].Type),
					Origin.y + HeaderHeight
						+ RowStep * static_cast<float>(VisibleRows[Index]));
			};
			int32 HoveredPass = -1;
			for (size_t Index : VisiblePasses)
			{
				const ImVec2 Min = NodeMin(Index);
				const ImVec2 Max(Min.x + NodeWidth, Min.y + NodeHeight);
				if (ImGui::IsMouseHoveringRect(Min, Max))
				{
					HoveredPass = static_cast<int32>(Index);
					break;
				}
			}
			const bool bSelectedPassVisible = SelectedPass >= 0
				&& static_cast<size_t>(SelectedPass) < bVisible.size()
				&& bVisible[SelectedPass];
			const int32 FocusedPass = HoveredPass >= 0
				? HoveredPass : bSelectedPassVisible ? SelectedPass : -1;

			for (const FRDGDependency& Dependency : Capture->Dependencies)
			{
				const size_t Before = FindPass(Dependency.BeforePass);
				const size_t After = FindPass(Dependency.AfterPass);
				if (Before >= Capture->Passes.size() || After >= Capture->Passes.size())
					continue;
				if (!bVisible[Before] || !bVisible[After]) continue;
				const bool bHighlighted = FocusedPass == static_cast<int32>(Before)
					|| FocusedPass == static_cast<int32>(After);
				if (bFocusDependencies && FocusedPass >= 0 && !bHighlighted) continue;
				const ImVec2 A = NodeMin(Before);
				const ImVec2 B = NodeMin(After);
				const uint32 BeforeLane = LaneOf(Capture->Passes[Before].Type);
				const uint32 AfterLane = LaneOf(Capture->Passes[After].Type);
				ImVec2 Start;
				ImVec2 End;
				ImVec2 ControlA;
				ImVec2 ControlB;
				if (BeforeLane == AfterLane)
				{
					Start = ImVec2(A.x + NodeWidth, A.y + NodeHeight * 0.5f);
					End = ImVec2(B.x + NodeWidth, B.y + NodeHeight * 0.5f);
					const size_t Span = VisibleRows[After] > VisibleRows[Before]
						? VisibleRows[After] - VisibleRows[Before]
						: VisibleRows[Before] - VisibleRows[After];
					const float GutterOffset = MonaImGui::ScaleUI(
						24.0f + 4.0f * static_cast<float>(Span % 5));
					ControlA = ImVec2(Start.x + GutterOffset, Start.y);
					ControlB = ImVec2(End.x + GutterOffset, End.y);
				}
				else
				{
					const bool bMovesRight = BeforeLane < AfterLane;
					Start = ImVec2(bMovesRight ? A.x + NodeWidth : A.x,
						A.y + NodeHeight * 0.5f);
					End = ImVec2(bMovesRight ? B.x : B.x + NodeWidth,
						B.y + NodeHeight * 0.5f);
					const float MiddleX = (Start.x + End.x) * 0.5f;
					ControlA = ImVec2(MiddleX, Start.y);
					ControlB = ImVec2(MiddleX, End.y);
				}
				ImVec4 Color = ImGui::GetStyleColorVec4(
					Dependency.ResourceName ? ImGuiCol_TextDisabled : ImGuiCol_CheckMark);
				if (!bHighlighted) Color.w *= 0.38f;
				DrawList->AddBezierCubic(Start, ControlA, ControlB, End,
					ImGui::GetColorU32(Color), bHighlighted ? 2.5f : 1.0f);
				const float DirectionX = End.x - ControlB.x;
				const float DirectionY = End.y - ControlB.y;
				const float DirectionLength = std::sqrt(
					DirectionX * DirectionX + DirectionY * DirectionY);
				if (DirectionLength > 0.0f)
				{
					const float UnitX = DirectionX / DirectionLength;
					const float UnitY = DirectionY / DirectionLength;
					const float ArrowLength = MonaImGui::ScaleUI(7.0f);
					const float ArrowWidth = MonaImGui::ScaleUI(3.5f);
					const ImVec2 Base(End.x - UnitX * ArrowLength,
						End.y - UnitY * ArrowLength);
					DrawList->AddTriangleFilled(End,
						ImVec2(Base.x - UnitY * ArrowWidth,
							Base.y + UnitX * ArrowWidth),
						ImVec2(Base.x + UnitY * ArrowWidth,
							Base.y - UnitX * ArrowWidth),
						ImGui::GetColorU32(Color));
				}
			}

			for (size_t Index : VisiblePasses)
			{
				const FRDGPassCapture& Pass = Capture->Passes[Index];
				const ImVec2 Min = NodeMin(Index);
				const ImVec2 Max(Min.x + NodeWidth, Min.y + NodeHeight);
				const bool bSelected = SelectedPass == static_cast<int32>(Index);
				ImVec4 Fill = ImGui::GetStyleColorVec4(
					bSelected ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg);
				if (!Filter.empty() && !bFilterMatch[Index]) Fill.w *= 0.45f;
				DrawList->AddRectFilled(Min, Max, ImGui::GetColorU32(Fill),
					MonaImGui::ScaleUI(4.0f));
				DrawList->AddRect(Min, Max,
					ImGui::GetColorU32(bSelected ? ImGuiCol_CheckMark : ImGuiCol_Border),
					MonaImGui::ScaleUI(4.0f), 0, bSelected ? 2.0f : 1.0f);
				DrawList->AddText(ImVec2(Min.x + MonaImGui::ScaleUI(8.0f),
					Min.y + MonaImGui::ScaleUI(7.0f)),
					ImGui::GetColorU32(ImGuiCol_Text), Pass.Name.c_str());
				const std::string Detail = std::format("T {}  B {}",
					Pass.TextureTransitions, Pass.BufferTransitions);
				DrawList->AddText(ImVec2(Min.x + MonaImGui::ScaleUI(8.0f),
					Min.y + MonaImGui::ScaleUI(25.0f)),
					ImGui::GetColorU32(ImGuiCol_TextDisabled), Detail.c_str());
				if (HoveredPass == static_cast<int32>(Index)
					&& ImGui::IsMouseClicked(ImGuiMouseButton_Left))
					SelectedPass = static_cast<int32>(Index);
				if (HoveredPass == static_cast<int32>(Index))
				{
					ImGui::BeginTooltip();
					ImGui::PushTextWrapPos(MonaImGui::ScaleUI(520.0f));
					ImGui::TextUnformatted(Pass.Name.c_str());
					constexpr size_t MaximumTooltipDependencies = 12;
					size_t DependencyCount = 0;
					for (const FRDGDependency& Dependency : Capture->Dependencies)
					{
						const size_t Before = FindPass(Dependency.BeforePass);
						const size_t After = FindPass(Dependency.AfterPass);
						if (Before == Index && After < Capture->Passes.size())
						{
							if (DependencyCount < MaximumTooltipDependencies)
								ImGui::BulletText("-> %s (%s)",
									Capture->Passes[After].Name.c_str(),
									Dependency.ResourceName ? Dependency.ResourceName->c_str() : "Explicit dependency");
							++DependencyCount;
						}
						else if (After == Index && Before < Capture->Passes.size())
						{
							if (DependencyCount < MaximumTooltipDependencies)
								ImGui::BulletText("<- %s (%s)",
									Capture->Passes[Before].Name.c_str(),
									Dependency.ResourceName ? Dependency.ResourceName->c_str() : "Explicit dependency");
							++DependencyCount;
						}
					}
					if (DependencyCount == 0) ImGui::TextDisabled("No dependencies");
					else if (DependencyCount > MaximumTooltipDependencies)
						ImGui::TextDisabled("+ %zu more dependencies",
							DependencyCount - MaximumTooltipDependencies);
					ImGui::PopTextWrapPos();
					ImGui::EndTooltip();
				}
			}
			if (VisiblePasses.empty())
				DrawList->AddText(ImVec2(Origin.x + MonaImGui::ScaleUI(15.0f),
					Origin.y + HeaderHeight), ImGui::GetColorU32(ImGuiCol_TextDisabled),
					"No passes match the filter.");
		}
		ImGui::EndChild();

		if (ImGui::CollapsingHeader("Resources and lifetimes"))
		{
			if (ImGui::BeginTable("RenderGraphResources", 4,
				ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders
				| ImGuiTableFlags_ScrollY, ImVec2(0.0f, MonaImGui::ScaleUI(240.0f))))
			{
				ImGui::TableSetupColumn("Resource");
				ImGui::TableSetupColumn("Kind");
				ImGui::TableSetupColumn("Lifetime");
				ImGui::TableSetupColumn("Preparation");
				ImGui::TableHeadersRow();
				for (size_t Index = 0; Index < Capture->Resources.size(); ++Index)
				{
					const FRDGResourceCapture& Resource = Capture->Resources[Index];
					ImGui::TableNextRow();
					ImGui::TableNextColumn(); ImGui::TextUnformatted(Resource.Name.c_str());
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(Resource.Kind == ERDGResourceKind::Texture
						? "Texture" : "Buffer");
					ImGui::TableNextColumn();
					if (Index < Capture->ResourceLifetimes.size())
						ImGui::Text("%u - %u", Capture->ResourceLifetimes[Index].FirstPass,
							Capture->ResourceLifetimes[Index].LastPass);
					else ImGui::TextDisabled("Unavailable");
					ImGui::TableNextColumn(); ImGui::TextUnformatted(Resource.Preparation.c_str());
				}
				ImGui::EndTable();
			}
		}
	}
} // namespace Durin::LevelEditor
