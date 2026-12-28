#include "Panels/RenderingDiagnostics.h"

#include "Application/MonaApplication.h"
#include "Client/SceneViewport.h"
#include "Engine/EngineGlobals.h"
#include "Misc/StringHelper.h"
#include "RDG/RDGDiagnostics.h"
#include "Rendering/MonaRenderer.h"
#include "Widgets/MWindow.h"

namespace Durin::LevelEditor::Diagnostics
{
	auto PassTypeLabel(ERDGPassType Type) -> const char*
	{
		switch (Type)
		{
		case ERDGPassType::Graphics: return "Graphics";
		case ERDGPassType::Compute: return "Compute";
		case ERDGPassType::Copy: return "Copy";
		}
		return "Unknown";
	}

	auto UseLabel(ERDGUse Use) -> const char*
	{
		switch (Use)
		{
		case ERDGUse::Read: return "Read";
		case ERDGUse::Write: return "Write";
		case ERDGUse::ReadWrite: return "Read / Write";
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
			Role = std::format("Shader binding {} ({})", Use.ShaderBindingName, Label);
		}
		else
		{
			switch (Use.Access)
			{
			case ERHIAccess::GraphicsShaderRead: Role = "Declared graphics shader read"; break;
			case ERHIAccess::ComputeShaderRead: Role = "Declared compute shader read"; break;
			case ERHIAccess::IndirectArgumentRead: Role = "Indirect arguments"; break;
			case ERHIAccess::TransferRead: Role = "Transfer source"; break;
			case ERHIAccess::TransferWrite: Role = "Transfer destination"; break;
			case ERHIAccess::ColorAttachmentReadWrite: Role = "Color attachment access"; break;
			case ERHIAccess::DepthStencilRead: Role = "Read-only depth/stencil attachment"; break;
			case ERHIAccess::DepthStencilReadWrite: Role = "Depth/stencil attachment access"; break;
			default: Role = "Declared access"; break;
			}
		}
		if (Resource.Kind == ERDGResourceKind::Buffer)
			return std::format("{} | bytes [{}, {})", Role, Use.BufferOffset, Use.BufferOffset + Use.BufferSize);
		const auto& Range = Use.TextureRange;
		return std::format("{} | aspect {:#x}, mips [{}, {}), layers [{}, {})", Role,
			static_cast<uint32>(Range.Aspects), Range.FirstMip, Range.FirstMip + Range.NumMips,
			Range.FirstArrayLayer, Range.FirstArrayLayer + Range.NumArrayLayers);
	}

	FPassFilter::FPassFilter(const FRDGCapture& Capture, std::string_view Filter)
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
	}

	auto FPassFilter::Find(uint32 Declaration) const -> size_t
	{
		auto It = Indices.find(Declaration);
		return It == Indices.end() ? Matches.size() : It->second;
	}

	auto InstanceCounts(const FSceneViewportRenderGraphSnapshot& Graph) -> std::string
	{
		const auto& Culling = Graph.InstanceCulling;
		const auto Count = [](std::optional<size_t> Value) { return Value ? std::to_string(*Value) : "N/A"; };
		auto Result = std::format("GBuffer local direct draws: {}  |  Indirect draws: {}",
			Count(Culling.LocalDirectDraws), Count(Culling.IndirectDraws));
		if (!Culling.PollVisibility) return Result;
		FGPUCullingVisibilityCounts Counts;
		switch (Culling.PollVisibility(Counts))
		{
		case ERHIGPUReadbackState::Ready:
			return Result + std::format("\nGPU instances: {} visible  |  {} culled  |  {} candidates", Counts.Visible, Counts.Culled, Counts.Candidates);
		case ERHIGPUReadbackState::Pending: return Result + "\nGPU instance readback pending";
		case ERHIGPUReadbackState::Failed: return Result + "\nGPU instance readback failed";
		case ERHIGPUReadbackState::Canceled: return Result + "\nGPU instance readback canceled";
		}
		return Result;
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

			auto CountRow(const char* Label, uint64 Count) -> void { Row(Label, std::to_string(Count)); }

			auto BudgetRow(const char* Label, uint64 Actual, uint64 Limit) -> void
			{
				if (Limit == std::numeric_limits<uint32>::max()) CountRow(Label, Actual);
				else Row(Label, std::format("{}  /  safety {}", Actual, Limit));
			}

			auto VisibilityRows(const FSceneViewVisibilityStatistics& Visibility) -> void
			{
				CountRow("Submitted primitives", Visibility.SubmittedPrimitives);
				CountRow("Passed frustum", Visibility.FrustumVisiblePrimitives);
				CountRow("Occlusion culled", Visibility.OcclusionCulledPrimitives);
				CountRow("Visible primitives", Visibility.VisiblePrimitives);
				CountRow("Main pass relevant", Visibility.DrawRelevantPrimitives);
			}

			auto Display() -> void
			{
				if (!Mona::FMonaApplication::IsInitialized()) return;
				auto& Application = Mona::FMonaApplication::Get();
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

			auto Frame(const FSceneViewStatistics& Statistics, const FEngineFrameTiming& Timing) -> void
			{
				Row("Frame interval", std::format("{:.2f} ms",
					Timing.FrameIntervalMilliseconds),
					"Wall-clock interval between completed engine frames, including work and waits.");
				Row("Engine tick", std::format("{:.2f} ms",
					Timing.EngineTickMilliseconds),
					"Main-thread elapsed time inside the engine tick, including world and editor updates. "
					"Excludes the following deferred work, UI frame construction, and submissions.");
				Row("UI frame build", std::format("{:.2f} ms",
					Timing.UIFrameBuildMilliseconds),
					"Main-thread elapsed time initializing the UI frame and drawing application windows and panels. "
					"Includes platform updates and waits within UI construction; excludes UI submission.");
				Row("Scene submission", std::format("{:.2f} ms",
					Timing.SceneSubmissionMilliseconds),
					"Main-thread elapsed time preparing scene views and submitting viewport redraw commands. "
					"Includes waits within redraw; not render-thread RDG or GPU execution time.");
				Row("UI submission", std::format("{:.2f} ms",
					Timing.UISubmissionMilliseconds),
					"Main-thread elapsed time finalizing UI draw data and submitting main and platform windows. "
					"Includes waits within UI submission; excludes frame sync and render-thread/GPU execution.");
				Row("Render sync wait", std::format("{:.2f} ms",
					Timing.RenderSyncWaitMilliseconds),
					"Time blocked on render-thread pacing; may include RHI, GPU, Present, and VSync backlog.");
				CountRow("Triangles", Statistics.Summary.Triangles);
				CountRow("Draw calls", Statistics.Summary.DrawCalls);
				VisibilityRows(Statistics.Visibility);
			}

			auto Graph(const FRDGCapture& Capture) -> void
			{
				const auto& Statistics = Capture.Statistics;
				Row("Passes", std::format("{} scheduled / {} declared",
					Statistics.ScheduledPasses, Statistics.DeclaredPasses));
				CountRow("Culled passes", Statistics.CulledPasses);
				CountRow("Dependencies", Statistics.Dependencies);
				CountRow("Texture transitions", Statistics.TextureTransitions);
				CountRow("Texture subresource transitions", Statistics.TextureTransitionSubresources);
				CountRow("Buffer transitions", Statistics.BufferTransitions);
				Row("Compile CPU", std::format("{} us",
					Statistics.CompileMicroseconds));
				Row("Execute CPU", std::format("{} us",
					Statistics.ExecuteMicroseconds));
				Row("Structural budgets", {});
				const FRDGBudget& Budget = Capture.Budget;
				BudgetRow("Passes", Statistics.DeclaredPasses, Budget.MaxPasses);
				BudgetRow("Dependencies", Statistics.Dependencies, Budget.MaxDependencies);
				BudgetRow("Texture transitions", Statistics.TextureTransitions,
					Budget.MaxTextureTransitions);
				BudgetRow("Buffer transitions", Statistics.BufferTransitions, Budget.MaxBufferTransitions);
			}

			auto Features(const FSceneViewStatistics& Statistics) -> void
			{
				VisibilityRows(Statistics.Visibility);
				Row("Static mesh", std::format("{} tris", Statistics.StaticMesh.Triangles));
				Row("Spline mesh", std::format("{} tris", Statistics.SplineMesh.Triangles));
				Row("Shadow", Statistics.Shadow.bEnabled
					? std::format("{} lights, {} projections, {} tris",
						Statistics.Shadow.ShadowedLights, Statistics.Shadow.Projections, Statistics.Shadow.Triangles)
					: "Off");
				Row("Lights (directional / point / spot)",
					std::format("{} / {} / {}", Statistics.Lights.Directional,
						Statistics.Lights.Point, Statistics.Lights.Spot));
				const FSceneViewVolumetricCloudStatistics& Cloud =
					Statistics.VolumetricCloud;
				Row("Volumetric cloud", Cloud.bEnabled
					? std::format("{} x {}, {} samples, {} retained bytes",
						Cloud.TargetWidth, Cloud.TargetHeight,
						Cloud.PrimarySamples + Cloud.LightSamples + Cloud.ShadowSamples,
						Cloud.RetainedBytes + Cloud.ShadowRetainedBytes)
					: "Off");
				Row("Cloud history", !Cloud.bHistoryAvailable
					? "Unavailable" : Cloud.bHistoryAccepted ? "Accepted" : "Rejected");
			}
		};
	}

	auto Overview(const FSceneViewportStatisticsSnapshot& Snapshot, const FEngineFrameTiming& Timing,
		const FRDGCapture* Capture) -> FMetrics
	{
		FReport Report;
		Report.Row("Display and Frame Rate", {});
		Report.Display();
		Report.Row("Frame", {});
		if (Snapshot.bAvailable) Report.Frame(Snapshot.Statistics, Timing);
		else Report.Row("Scene statistics are unavailable.", {});
		Report.Row("Render Graph", {});
		if (Capture) Report.Graph(*Capture);
		else Report.Row("No graph captured.", {});
		return std::move(Report.Rows);
	}

	auto Scene(const FSceneViewportStatisticsSnapshot& Snapshot) -> FMetrics
	{
		FReport Report;
		if (Snapshot.bAvailable) Report.Features(Snapshot.Statistics);
		else Report.Row("Scene statistics are unavailable.", {});
		return std::move(Report.Rows);
	}
}
