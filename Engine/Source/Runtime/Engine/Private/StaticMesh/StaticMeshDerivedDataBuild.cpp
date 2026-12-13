#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMesh/IMeshBuilderModule.h"
#include "StaticMeshBuildPrivate.h"
#include "Asset/AssetBuildTaskContext.h"
#include "StaticMesh/StaticMeshCompilationTestSupport.h"

#if DURIN_WITH_EDITOR
	#include "DerivedDataRequestOwner.h"
	#include "DerivedDataBuildSession.h"

	#include "Asset/ResourceBuildDiagnostic.h"
#endif
#include "StaticMeshSharedOutput.h"
#include "StaticMesh/StaticMeshDerivedData.h"
#include "StaticMesh/StaticMeshDerivedDataKey.h"

namespace Durin
{
#if DURIN_WITH_EDITOR
	namespace
	{
		DerivedData::FBuildSessionFactory Sessions({
			.Input = {.MaximumTotalBytes = MaximumStaticMeshSourceBytes + 64ull * 1024 * 1024},
			.Output = {.MaximumTotalBytes = MaximumStaticMeshPayloadBytes},
		});

		auto CheckRenderPreparationBudget(const FStaticMeshRenderData& Render, uint64 MaximumWorkingSetBytes)
			-> std::expected<void, std::string>
		{
			const auto Fail = [](std::string Error) { return std::unexpected(std::move(Error)); };
			const auto BudgetFailure = [&](std::string_view Reason, const FAssetBuildMemoryEstimate& Memory) {
				return Fail(MakeAssetBuildDiagnostic(std::format("{} Limit {}, accumulated {}, rejected {} x {} bytes.",
					Reason, Memory.Limit, Memory.Bytes, Memory.RejectedCount, Memory.RejectedWidth)));
			};
			FAssetBuildMemoryEstimate Memory{MaximumWorkingSetBytes};
			if (!Memory.Add(1, 1024 * 1024) || !Memory.Add(Render.MaterialSlots.capacity(), 32768)
				|| !Memory.Add(Render.LODResources.capacity(), sizeof(FStaticMeshLODResources)))
				return BudgetFailure("StaticMesh render metadata exceeds its reservation.", Memory);
			for (const auto& LOD : Render.LODResources)
			{
				if (!Memory.Add(LOD.VertexBuffers.PositionVertexBuffer.GetPositionCapacity(), 512)
					|| !Memory.Add(LOD.IndexBuffer.GetIndicesCapacity(), 192)
					|| !Memory.Add(LOD.Sections.capacity(), sizeof(FStaticMeshSection)))
					return BudgetFailure("StaticMesh render preparation working set exceeds its reservation.", Memory);
			}
			return {};
		}

		auto RestoreRuntimeMetadata(
			std::span<const FStaticMeshBuildMaterialSlot> MaterialSlots,
			FStaticMeshRenderData& RenderData) -> std::expected<void, std::string>
		{
			if (RenderData.MaterialSlots.size() != MaterialSlots.size())
			{
				return std::unexpected(std::format("Cached material slot count {} does not match {}.", RenderData.MaterialSlots.size(), MaterialSlots.size()));
			}
			for (size_t SlotIndex = 0; SlotIndex < MaterialSlots.size(); ++SlotIndex)
			{
				RenderData.MaterialSlots[SlotIndex].Name =
					MaterialSlots[SlotIndex].Name.ToString();
				RenderData.MaterialSlots[SlotIndex].SourceMaterialIndex =
					MaterialSlots[SlotIndex].SourceMaterialIndex;
			}
			for (size_t LODIndex = 0; LODIndex < RenderData.LODResources.size(); ++LODIndex)
				for (size_t SectionIndex = 0;
					SectionIndex < RenderData.LODResources[LODIndex].Sections.size();
					++SectionIndex)
					RenderData.LODResources[LODIndex].Sections[SectionIndex].Name =
						std::format("LOD{}_Section{}", LODIndex, SectionIndex);
			return {};
		}

	}

#endif

#if DURIN_WITH_EDITORONLY_DATA && DURIN_WITH_EDITOR
	namespace StaticMeshPrivate
	{
		static auto GetRenderRequestError(const FStaticMeshBuildRequest& Request, uint64 MaximumWorkingSetBytes)
			-> const char*
		{
			if (!Request.Source.IsValid() || !std::isfinite(Request.Settings.NormalizedSize)
				|| Request.Settings.NormalizedSize <= 0)
				return "StaticMesh render source or normalization is invalid.";
			FAssetBuildMemoryEstimate SourceMemory{MaximumWorkingSetBytes};
			if (!SourceMemory.Add(Request.Source.GetDecodedGeometrySize(), 8)
				|| !SourceMemory.Add(Request.Source.GetMeshCount(), sizeof(FMeshDescriptionSection))
				|| !SourceMemory.Add(uint64(Request.Source.GetMaterialSlotCount()) * Request.Source.GetNumLODs(), 32768)
				|| !SourceMemory.Add(Request.Settings.MaterialSlots.size(), 32768))
				return "StaticMesh decoded source exceeds its reservation.";
			if (Request.Settings.MaterialSlots.size() > MaximumMeshMaterialSlots)
				return "StaticMesh material-slot input exceeds the slot limit.";
			std::unordered_set<FName> SlotNames;
			std::unordered_set<uint32> SourceIndices;
			for (const auto& Slot : Request.Settings.MaterialSlots)
			{
				if (Slot.Name.IsNone() || !SlotNames.insert(Slot.Name).second
					|| Slot.SourceName.size() > 4096 || !SourceIndices.insert(Slot.SourceMaterialIndex).second)
					return "StaticMesh requires bounded, uniquely named material slots with unambiguous source indices.";
			}
			return nullptr;
		}

		static auto SubmitRenderBuild(FStaticMeshBuildRequest& Request, std::optional<uint64> BuilderVersion,
			DerivedData::IRequestOwner& Owner, uint64 MaximumWorkingSetBytes,
			DerivedData::FBuildCompletionCallback Completion) -> void
		{
			auto Fail = [&](const char* Error) {
				Completion(DerivedData::FBuildCompleteParams::Error({}, DerivedData::EBuildExecutionFlags::None, Error));
			};
			if (const auto* Error = GetRenderRequestError(Request, MaximumWorkingSetBytes)) return Fail(Error);
			if (!BuilderVersion)
			{
				const auto* Module = IMeshBuilderModule::Get();
				if (!Module) return Fail("The MeshBuilder module is unavailable.");
				BuilderVersion = Module->GetBuildVersion();
			}
			const auto SlotCount = uint32(Request.Settings.MaterialSlots.size());
			auto Definition = MakeStaticMeshSessionDefinition(SlotCount, *BuilderVersion);
			if (!Definition) return Fail("StaticMesh build definition is invalid.");

			using DerivedData::EBuildPolicy;
			const auto Policy = Request.bPersistDerivedData ? EBuildPolicy::Default : EBuildPolicy::Build | EBuildPolicy::CacheQuery;
			auto Resolver = MakeRenderInputResolver(Request);
			// The resolver retains canonical bulk before the optional decoded geometry is released.
			Request.Source.ReleaseGeometry();
			auto Session = Sessions.CreateSession("StaticMesh", std::move(Resolver),
				[SlotCount](const auto&, const auto& Output) { return ValidateSharedOutput(Output, SlotCount); });
			Session.Build(*Definition, {}, Policy, Owner, std::move(Completion));
		}

		auto ConsumeRenderBuild(const FStaticMeshBuildSettings& Settings, DerivedData::FBuildCompleteParams Completion,
			uint64 MaximumWorkingSetBytes) -> FRenderBuildResult
		{
			if (Completion.Status != DerivedData::EStatus::Ok)
			{
				auto Description = AssetPrivate::GetBuildFailureDiagnostic(Completion, "StaticMesh derived-data build failed.");
				return std::unexpected(MakeAssetBuildDiagnostic(std::move(Description)));
			}
			auto Product = StaticMeshPrivate::AssembleSharedOutput(Completion.Output);
			if (!Product) return std::unexpected(MakeAssetBuildDiagnostic(std::move(Product.error())));
			if (auto Metadata = RestoreRuntimeMetadata(Settings.MaterialSlots, **Product); !Metadata)
				return std::unexpected(MakeAssetBuildDiagnostic(std::move(Metadata.error())));
			if (auto Budget = CheckRenderPreparationBudget(**Product, MaximumWorkingSetBytes); !Budget) return std::unexpected(std::move(Budget.error()));
			return std::move(*Product);
		}
		auto DispatchRenderBuild(FStaticMeshBuildRequest& Request, uint64 BuilderVersion,
			DerivedData::IRequestOwner& Owner, std::function<bool()> IsCancellationRequested, uint64 MaximumWorkingSetBytes,
			DerivedData::FBuildCompletionCallback Completion) -> void
		{
			if (IsCancellationRequested && IsCancellationRequested()) { Completion(DerivedData::FBuildCompleteParams::Canceled({}, DerivedData::EBuildExecutionFlags::None)); return; }

			SubmitRenderBuild(Request, BuilderVersion, Owner, MaximumWorkingSetBytes, std::move(Completion));
		}

		auto ShutdownBuildSessions() -> void
		{ Sessions.Reset(); }
	}
	namespace AssetPrivate
	{
		auto SetStaticMeshAsyncCacheForTests(std::shared_ptr<DerivedData::ICache> Cache) -> void
		{
			Sessions.Reset(std::move(Cache));
		}
	}
#endif

#if DURIN_WITH_EDITORONLY_DATA
	auto BuildStaticMeshRenderData(FStaticMeshBuildRequest Request,
		uint64 MaximumWorkingSetBytes) -> std::expected<std::unique_ptr<FStaticMeshRenderData>, std::string>
	{
#if !DURIN_WITH_EDITOR
		return std::unexpected(MakeAssetBuildDiagnostic("StaticMesh build orchestration is unavailable outside editor builds."));
#else
		std::optional<DerivedData::FRequestOwner> LocalOwner;
		auto& Owner = Request.RequestOwner ? *Request.RequestOwner : LocalOwner.emplace();
		std::optional<DerivedData::FBuildCompleteParams> Result;
		StaticMeshPrivate::SubmitRenderBuild(Request, std::nullopt, Owner, MaximumWorkingSetBytes,
			[&](auto Value) { Result.emplace(std::move(Value)); });
		Owner.Wait();
		require(Result.has_value());
		return StaticMeshPrivate::ConsumeRenderBuild(Request.Settings, std::move(*Result), MaximumWorkingSetBytes);
#endif
	}
#endif

}
