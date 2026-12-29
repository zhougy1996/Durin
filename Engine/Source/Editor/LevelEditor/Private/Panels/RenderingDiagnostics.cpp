#include "Panels/RenderingDiagnostics.h"

#include "Framework/Application/SlateApplication.h"
#include "Client/SceneViewport.h"
#include "Engine/EngineGlobals.h"
#include "Misc/StringHelper.h"
#include "RDG/RDGDiagnostics.h"
#include "Rendering/MonaRenderer.h"
#include "Widgets/MWindow.h"
#include "Viewport/ViewportStatistics.h"

namespace Durin::LevelEditor::Diagnostics
{
	auto PassTypeLabel(const FRDGPassCapture& Pass) -> const char*
	{
		if (Pass.RequestedQueue == ERDGQueueAssignment::AsyncCompute)
			return Pass.ResolvedQueue == ERDGQueueAssignment::AsyncCompute ? "Async Compute" : "Async -> Graphics";
		switch (Pass.Type)
		{
		case ERDGAccessDomain::Graphics: return "Graphics";
		case ERDGAccessDomain::Compute: return "Compute";
		case ERDGAccessDomain::Copy: return "Copy";
		}
		return "Unknown";
	}

	auto DescribeUse(const FRDGParameterCapture& Use, const FRDGResourceCapture& Resource) -> std::string
	{
		std::string Role;
		if (Use.ShaderBindingType)
		{
			const auto Type = *Use.ShaderBindingType;
			const char* Label = Type == ERHIBindingType::Texture ? "Texture SRV" :
				Type == ERHIBindingType::StorageImage ? "Texture UAV" :
				Type == ERHIBindingType::TexelBufferSRV ? "Texel buffer SRV" :
				Type == ERHIBindingType::TexelBufferUAV ? "Texel buffer UAV" :
				Type == ERHIBindingType::BufferSRV ? "Buffer SRV" :
				Type == ERHIBindingType::BufferUAV ? "Buffer UAV" : "Unknown";
			Role = Label;
			if (!Use.ShaderBindingName.empty()) Role += " · " + Use.ShaderBindingName;
		}
		else
		{
			switch (Use.Access)
			{
			case ERHIAccess::GraphicsShaderRead: Role = "Graphics shader read"; break;
			case ERHIAccess::ComputeShaderRead: Role = "Compute shader read"; break;
			case ERHIAccess::IndirectArgumentRead: Role = "Indirect arguments"; break;
			case ERHIAccess::TransferRead: Role = "Transfer source"; break;
			case ERHIAccess::TransferWrite: Role = "Transfer destination"; break;
			case ERHIAccess::ColorAttachmentReadWrite: Role = "Color attachment"; break;
			case ERHIAccess::DepthStencilRead: Role = "Read-only depth/stencil attachment"; break;
			case ERHIAccess::DepthStencilReadWrite: Role = "Depth/stencil attachment"; break;
			default: Role = "Declared access"; break;
			}
		}
		if (Resource.Kind == ERDGResourceKind::Buffer)
			return std::format("{} · bytes [{}, {})", Role, Use.BufferOffset, Use.BufferOffset + Use.BufferSize);
		const auto& Range = Use.TextureRange;
		const auto Aspect = Range.Aspects == ERHITextureAspect::Color ? "Color" :
			Range.Aspects == ERHITextureAspect::Depth ? "Depth" :
			Range.Aspects == ERHITextureAspect::Stencil ? "Stencil" :
			Range.Aspects == (ERHITextureAspect::Depth | ERHITextureAspect::Stencil) ? "Depth/stencil" : "Unknown";
		auto Span = [](const char* Name, uint32 Start, uint32 Count) {
			return Count == 1 ? std::format("{} {}", Name, Start) : std::format("{}s [{}, {})", Name, Start, Start + Count);
		};
		return std::format("{} · {} · {} · {}", Role, Aspect,
			Span("mip", Range.FirstMip, Range.NumMips), Span("layer", Range.FirstArrayLayer, Range.NumArrayLayers));
	}

	FPassFilter::FPassFilter(const FRDGCapture& Capture, std::string_view Filter, bool OnlyData)
		: DataOnly(OnlyData)
	{
		const auto Count = Capture.Passes.size();
		for (size_t I = 0; I < Count; ++I)
		{
			Indices.emplace(Capture.Passes[I].DeclarationIndex, I);
			Matches.push_back(Filter.empty() || StringUtils::ContainsInsensitive(Capture.Passes[I].Name, Filter));
		}
		Visible = Matches;
		if (!Filter.empty())
			for (const auto& Dependency : Capture.Dependencies)
			{
				const auto A = Find(Dependency.BeforePass), B = Find(Dependency.AfterPass);
				if (A < Count && B < Count && (Matches[A] || Matches[B])) Visible[A] = Visible[B] = true;
			}
		Rows.resize(Count, Count);
		for (size_t I = 0; I < Count; ++I)
			if (Visible[I])
			{
				Rows[I] = Passes.size();
				Passes.push_back(I);
			}

		// Edges carry names only. Match the same captured resource at both ends.
		std::vector<std::vector<const FRDGParameterCapture*>> Uses(Count);
		ResourceUsers.resize(Capture.Resources.size());
		for (const auto& Field : Capture.Parameters)
		{
			const auto Pass = Find(Field.PassDeclarationIndex);
			if (Pass >= Count || !Field.bPresent || Field.ResourceId >= ResourceUsers.size()) continue;
			Uses[Pass].push_back(&Field);
			auto [It, Added] = ResourceUsers[Field.ResourceId].emplace(Pass, Field.Use);
			if (!Added && It->second != Field.Use) It->second = ERDGUse::ReadWrite;
		}
		std::map<std::pair<size_t, size_t>, FLink> Grouped;
		for (const auto& Edge : Capture.Dependencies)
		{
			const auto A = Find(Edge.BeforePass), B = Find(Edge.AfterPass);
			if (A >= Count || B >= Count || !Visible[A] || !Visible[B]) continue;
			auto Kind = ELinkKind::Other;
			bool Load = false;
			std::optional<uint32> Resource;
			for (const auto* Use : Uses[B])
			{
				if (Capture.Resources[Use->ResourceId].Name != Edge.ResourceName) continue;
				const auto& Users = ResourceUsers[Use->ResourceId];
				const auto Before = Users.find(A);
				if (Before == Users.end()) continue;
				Resource = Use->ResourceId;
				if (Before->second == ERDGUse::Read) continue;

				// Attachment Load preserves previous pixels even for disjoint atlas tiles.
				const bool Attachment = Use->Access == ERHIAccess::ColorAttachmentReadWrite
					|| Use->Access == ERHIAccess::DepthStencilReadWrite;
				if (Use->Use == ERDGUse::Read || (Use->Use == ERDGUse::ReadWrite && !Attachment))
				{
					Kind = ELinkKind::Data;
					break;
				}
				Kind = ELinkKind::WriteOrder;
				Load |= Attachment && Use->LoadAction == ERHIRenderTargetLoadAction::Load;
			}
			// Keep row identities stable, but exclude hidden reasons before grouping and layering.
			if (DataOnly && Kind != ELinkKind::Data) continue;
			auto& Link = Grouped[{Rows[A], Rows[B]}];
			if (Resource) Link.Resources.push_back(*Resource);
			Link.Kind = std::max(Link.Kind, Kind);
			if (!Link.Reasons.empty()) Link.Reasons += "\n";
			if (Kind == ELinkKind::Data) Link.Reasons += "Data · ";
			if (Kind == ELinkKind::WriteOrder) Link.Reasons += Load ? "Write order (Load) · " : "Write order · ";
			Link.Reasons += Edge.ResourceName.value_or("Explicit dependency");
		}

		// Longest predecessor path, independent of the capture's declaration order.
		const auto N = Passes.size();
		std::vector<std::vector<size_t>> Next(N);
		std::vector<size_t> Incoming(N), Ready;
		for (auto& [Pair, Link] : Grouped)
		{
			const auto [From, To] = Pair;
			Link.From = From;
			Link.To = To;
			Links.push_back(std::move(Link));
			Next[From].push_back(To);
			++Incoming[To];
		}
		Columns.resize(N);
		for (size_t I = 0; I < N; ++I)
			if (!Incoming[I]) Ready.push_back(I);
		for (size_t I = 0; I < Ready.size(); ++I)
		{
			const auto From = Ready[I];
			for (auto To : Next[From])
			{
				Columns[To] = std::max(Columns[To], Columns[From] + 1);
				if (!--Incoming[To]) Ready.push_back(To);
			}
		}
		// Order adjacent stages by their upstream lanes. Keep capture order for ties.
		std::vector<std::vector<size_t>> Stages;
		for (size_t Row = 0; Row < N; ++Row)
		{
			const auto Column = Columns[Row];
			if (Column >= Stages.size()) Stages.resize(Column + 1);
			Stages[Column].push_back(Row);
		}
		Lanes.resize(N);
		std::vector<float> Position(N);
		std::vector<size_t> Parents(N);
		for (auto& Stage : Stages)
		{
			ColumnSizes.push_back(Stage.size());
			for (auto Row : Stage)
				if (Parents[Row]) Position[Row] /= Parents[Row];
			std::ranges::stable_sort(Stage, {}, [&](size_t Row) { return Position[Row]; });
			for (size_t Lane = 0; Lane < Stage.size(); ++Lane)
			{
				const auto Row = Stage[Lane];
				Lanes[Row] = Lane;
				for (auto To : Next[Row])
					if (Columns[To] == Columns[Row] + 1)
					{
						Position[To] += Lane;
						++Parents[To];
					}
			}
		}
	}

	auto FPassFilter::Find(uint32 Declaration) const -> size_t
	{
		auto It = Indices.find(Declaration);
		return It == Indices.end() ? Matches.size() : It->second;
	}

	namespace
	{
		struct FReport
		{
			FMetrics Rows;

			auto Row(std::string Label, std::string Value, const char* Hint = nullptr) -> void
			{
				Rows.push_back({std::move(Label), std::move(Value), Hint});
			}

			auto Section(const char* Label) -> void
			{
				Rows.push_back({Label, {}, nullptr, EMetricKind::Section});
			}

			auto CountRow(const char* Label, uint64 Count) -> void { Row(Label, std::to_string(Count)); }

			auto VisibilityRows(const FSceneViewVisibilityStatistics& Visibility) -> void
			{
				Section("Visibility");
				CountRow("Submitted primitives", Visibility.SubmittedPrimitives);
				CountRow("Passed frustum", Visibility.FrustumVisiblePrimitives);
				CountRow("Occlusion culled", Visibility.OcclusionCulledPrimitives);
				if (Visibility.SubmittedPrimitives)
					Row("Visible primitives", std::format("{} ({:.1f}%)", Visibility.VisiblePrimitives,
						100.0 * Visibility.VisiblePrimitives / Visibility.SubmittedPrimitives), "Share of submitted primitives.");
				else CountRow("Visible primitives", Visibility.VisiblePrimitives);
				CountRow("Main pass relevant", Visibility.DrawRelevantPrimitives);
			}

			auto Display() -> void
			{
				if (!Mona::FSlateApplication::IsInitialized()) return;
				auto& Application = Mona::FSlateApplication::Get();
				if (auto* Renderer = Application.GetRenderer())
				{
					const bool bVSync = Renderer->GetPresentationPolicyOverride()
						.value_or(EViewportPresentationPolicy::FramePaced) != EViewportPresentationPolicy::Unsynchronized;
					Row("Vertical sync", bVSync ? "Enabled" : "Disabled",
						"Requested presentation policy. The actual mode depends on platform support.");
					for (const auto& Window : Application.GetWindows())
					{
						const auto Mode = Renderer->GetViewportPresentMode(*Window);
						const char* Label = "Unavailable / pending";
						switch (Mode)
						{
						case EViewportPresentMode::Immediate: Label = "Immediate"; break;
						case EViewportPresentMode::Mailbox: Label = "Mailbox"; break;
						case EViewportPresentMode::Fifo: Label = "FIFO"; break;
						default: break;
						}
						Row(Window->GetTitle(), !bVSync && Mode != EViewportPresentMode::Immediate
							&& Mode != EViewportPresentMode::Unavailable
							? std::format("{} (synchronized fallback)", Label) : std::string(Label),
							"Actual presentation mode of this window's swapchain. Updates after the next window draw.");
					}
				}
			}

			auto Frame(const FSceneViewportStatisticsSnapshot& Snapshot, const FEngineFrameTiming& Timing, float FPS) -> void
			{
				const float Interval = Timing.FrameIntervalMilliseconds;
				Rows.push_back({"FPS", FPS > 0 ? std::format("{:.1f}", FPS) : "--",
					"Editor frames per second across all windows.", EMetricKind::Summary});
				Rows.push_back({"Frame interval", Interval > 0 ? std::format("{:.2f} ms", Interval) : "--",
					"Wall-clock interval between completed engine frames, including work and waits.", EMetricKind::Summary});
				Rows.push_back({"Triangles", Snapshot.bAvailable
					? FormatViewportStatistic(Snapshot.Statistics.GetMainPassTriangles()) : "--",
					"Main pass triangles in the scene viewport.", EMetricKind::Summary});

				Section("Frame timing");
				auto Phase = [&](const char* Label, float Ms, const char* Hint) {
					Row(Label, std::format("{:.2f} ms", Ms), Hint);
				};
				Phase("Engine tick", Timing.EngineTickMilliseconds,
					"Main-thread elapsed time inside the engine tick, including world and editor updates. "
					"Excludes the following deferred work, UI frame construction, and submissions.");
				Phase("UI frame build", Timing.UIFrameBuildMilliseconds,
					"Main-thread elapsed time initializing the UI frame and drawing application windows and panels. "
					"Includes platform updates and waits within UI construction; excludes UI submission.");
				Phase("Scene submission", Timing.SceneSubmissionMilliseconds,
					"Main-thread elapsed time preparing scene views and submitting viewport redraw commands. "
					"Includes waits within redraw; not render-thread RDG or GPU execution time.");
				Phase("UI submission", Timing.UISubmissionMilliseconds,
					"Main-thread elapsed time finalizing UI draw data and submitting main and platform windows. "
					"Includes waits within UI submission; excludes frame sync and render-thread/GPU execution.");
				Phase("Render sync wait", Timing.RenderSyncWaitMilliseconds,
					"Time blocked on render-thread pacing; may include RHI, GPU, Present, and VSync backlog.");
				if (Snapshot.bAvailable) VisibilityRows(Snapshot.Statistics.Visibility);
				else
				{
					Section("Visibility");
					Row("Scene statistics", "Unavailable");
				}
			}

			auto Graph(const FRDGCapture& Capture) -> void
			{
				Row("Passes", std::format("{} retained / {} declared", Capture.Passes.size(), Capture.DeclaredPasses));
				CountRow("Resources", Capture.Resources.size());
				CountRow("Dependencies", Capture.Dependencies.size());
				Row("Compile CPU", std::format("{} us", Capture.Timing.CompileMicroseconds));
				Row("Execute CPU", std::format("{} us", Capture.Timing.ExecuteMicroseconds));
			}

			auto Features(const FSceneViewStatistics& Statistics) -> void
			{
				VisibilityRows(Statistics.Visibility);
				Section("Geometry");
				CountRow("Main pass triangles", Statistics.GetMainPassTriangles());
				Row("Static mesh", std::format("{} tris", Statistics.StaticMesh.Triangles));
				Row("Spline mesh", std::format("{} tris", Statistics.SplineMesh.Triangles));
				Section("Lighting and shadows");
				Row("Shadow", Statistics.Shadow.bEnabled
					? std::format("{} lights, {} projections, {} tris",
						Statistics.Shadow.ShadowedLights, Statistics.Shadow.Projections, Statistics.Shadow.Triangles)
					: "Off");
				Row("Lights (directional / point / spot)",
					std::format("{} / {} / {}", Statistics.Lights.Directional,
						Statistics.Lights.Point, Statistics.Lights.Spot));
				const FSceneViewVolumetricCloudStatistics& Cloud =
					Statistics.VolumetricCloud;
				Section("Volumetric clouds");
				if (!Cloud.bEnabled)
				{
					Row("Volumetric cloud", "Off");
					return;
				}
				Row("Target", std::format("{} x {}", Cloud.TargetWidth, Cloud.TargetHeight));
				CountRow("Samples", Cloud.PrimarySamples + Cloud.LightSamples + Cloud.ShadowSamples);
				Row("Retained memory", std::format("{:.2f} MiB", (Cloud.RetainedBytes + Cloud.ShadowRetainedBytes) / 1048576.0));
				Row("Cloud history", !Cloud.bHistoryAvailable
					? "Unavailable" : Cloud.bHistoryAccepted ? "Accepted" : "Rejected");
			}
		};
	}

	auto Overview(const FSceneViewportStatisticsSnapshot& Snapshot, const FEngineFrameTiming& Timing,
		float FramesPerSecond, const FRDGCapture* Capture) -> FMetrics
	{
		FReport Report;
		Report.Frame(Snapshot, Timing, FramesPerSecond);
		Report.Section("Display and VSync");
		Report.Display();
		Report.Section("Captured render graph");
		if (Capture) Report.Graph(*Capture);
		else Report.Row("Capture", "Unavailable");
		return std::move(Report.Rows);
	}

	auto Scene(const FSceneViewportStatisticsSnapshot& Snapshot) -> FMetrics
	{
		FReport Report;
		if (Snapshot.bAvailable) Report.Features(Snapshot.Statistics);
		else Report.Row("Scene statistics", "Unavailable");
		return std::move(Report.Rows);
	}
}
