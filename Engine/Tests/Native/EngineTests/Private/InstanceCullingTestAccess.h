#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "ComputeShaderUtils.h"
#include "Renderers/MeshPassProcessor.h"

namespace Durin
{
	struct FInstanceCullingContextTestAccess
	{
		// Contract fixtures can exercise generated work without publishing global shaders.
		static auto Create(FInstanceCullingManager& Manager, const FSceneView& View, RendererPrivate::EMeshPipelinePass Pass,
			bool Cull = true, bool Observe = false, FInstanceCullingTelemetry* Stats = nullptr) -> std::unique_ptr<FInstanceCullingContext>
		{
			auto Context = std::make_unique<FInstanceCullingContext>(Pass);
			Context->Initialize(Manager, View, nullptr);
			Context->BuildStats = Stats ? Stats : Manager.Graph.AllocObject<FInstanceCullingTelemetry>();
			Context->bCullInstances = Cull;
			Context->bObserveVisibility = Observe;
			return Context;
		}

		static auto Setup(FInstanceCullingContext& Context, RendererPrivate::FMeshCommandOneFrameArray& Visible,
			std::span<const RendererPrivate::FMeshDrawInstance> Sources, const FGPUSceneDynamicContext& Submission,
			FInstanceCullingAdmissionDiagnostics* Diagnostics = nullptr, bool Merge = true) -> bool
		{
			Context.SetupGeneratedCommands(Visible, Sources, Submission, Merge);
			if (Diagnostics) *Diagnostics = Context.Admission;
			return Context.NumInstances() != 0;
		}

		static auto& Generic(const FInstanceCullingContext& Context) { return Context.Generic; }
		static auto& UnCulled(const FInstanceCullingContext& Context) { return Context.UnCulled; }
		static auto SetStorageLimit(FInstanceCullingManager& Manager, uint32 Bytes) { return std::exchange(Manager.MaxStorageBytes, Bytes); }

		static void AddFallbackId(FInstanceCullingContext& Context, FGPUSceneDynamicContext& Submission, uint32 Id)
		{
			Context.DirectIds.push_back(Id);
			Context.DirectSubmission = &Submission;
		}

		static void AddDispatchInputs(FInstanceCullingContext& Context, uint32 Base, uint32 Count, uint32 GenericCount)
		{
			require(Context.Generic.Add(Base, GenericCount, 0));
			Context.IndirectArgs.push_back({.IndexCount = 3});
			Context.UnCulled.ReserveStorage(Count - GenericCount);
			for (uint32 I = GenericCount; I < Count; ++I) Context.UnCulled.AddSingle(Base + I);
		}

		static void SetPortableLimit(FInstanceCullingManager& Manager, bool Wrapped)
		{
			Manager.DispatchLimits[0] = 65535;
			Manager.MaxGroups = Wrapped ? FComputeShaderUtils::GetMaxGroupCountWrapped(Manager.DispatchLimits) : 65535;
		}
	};
} // namespace Durin
