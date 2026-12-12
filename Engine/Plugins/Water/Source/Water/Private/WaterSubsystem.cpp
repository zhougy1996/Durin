#include "WaterSubsystem.h"
#include "WaterZone.h"

#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "Engine/World.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/WaterSceneData.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Misc/Time.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		class FWaterRenderResources final : public FWaterSceneData
		{
		public:
			explicit FWaterRenderResources(std::vector<FVector4f> InData) : Data(std::move(InData)) {}

			auto InitRHI(FRHICommandListBase& Commands) -> void override
			{
				const auto Bytes = static_cast<uint32>(Data.size() * sizeof(FVector4f));
				auto Desc = FRHIBufferCreateDesc::Create("Water.Data", Bytes, sizeof(FVector4f),
					EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::Static);
				Desc.InitialData = {Data.data(), Bytes};
				Buffer = GDynamicRHI->RHICreateBuffer(static_cast<FRHICommandListImmediate&>(Commands), Desc);
			}
			auto ReleaseRHI() -> void override { Buffer = {}; }

		private:
			const std::vector<FVector4f> Data;
		};
	}

	auto DWaterSubsystem::PublishWaterData(std::vector<FVector4f> Data) -> void
	{
		WaterData = CreateRenderResource<FWaterRenderResources>(std::move(Data));
		EnqueueRenderCommand("PublishWaterData", [Scene = GetWorld()->GetRenderScene(), Resource = WaterData](FRHICommandListImmediate& Commands) {
			Resource->InitResource(Commands);
			Scene->SetWaterData_RenderThread(Resource);
		});
	}

	auto DWaterSubsystem::ReleaseWaterData() -> void
	{
		// Keep the previous generation alive until preceding draws and proxy removals have run.
		if (WaterData)
			EnqueueRenderCommand("ReleaseWaterData", [Resource = std::move(WaterData)](FRHICommandListImmediate&) mutable {
				Resource.reset();
			});
	}

	DWaterSubsystem::DWaterSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}

	auto DWaterSubsystem::GetWaterTimeSeconds() const -> double { return FTime::Seconds() - GStartTime; }

	auto DWaterSubsystem::RegisterBody(DWaterBodyComponent& Body) -> void
	{
		CheckGameThread();
		if (std::ranges::none_of(Bodies, [&](const auto& Entry) { return Entry.Get() == &Body; })) Bodies.emplace_back(&Body);
		InvalidateZones();
	}

	auto DWaterSubsystem::UnregisterBody(DWaterBodyComponent& Body) -> void
	{
		CheckGameThread();
		std::erase_if(Bodies, [&](const auto& Entry) { const auto* Value = Entry.Get(); return !Value || Value == &Body; });
		InvalidateZones();
	}

	auto DWaterSubsystem::GetSortedBodies() const -> std::vector<const DWaterBodyComponent*>
	{
		std::vector<const DWaterBodyComponent*> Sorted;
		Sorted.reserve(Bodies.size());
		for (const auto& Entry : Bodies)
			if (const auto* Body = Entry.Get()) Sorted.push_back(Body);
		std::ranges::sort(Sorted, [](const auto* A, const auto* B) {
			if (A->GetPriority() != B->GetPriority()) return A->GetPriority() > B->GetPriority();
			return A->GetObjectPath() < B->GetObjectPath();
		});
		return Sorted;
	}

	auto DWaterSubsystem::QueryWater(FVector3 WorldPoint, std::optional<double> Seconds) const -> std::optional<FWaterBodySample>
	{
		CheckGameThread();
		const double Time = Seconds ? *Seconds : GetWaterTimeSeconds();
		for (const auto* Body : GetSortedBodies())
			if (auto Sample = Body->QueryWater(WorldPoint, Time)) return Sample;
		return {};
	}

	auto DWaterSubsystem::RegisterZone(DWaterZoneComponent& NewZone) -> bool
	{
		if (Zone.Get() && Zone.Get() != &NewZone) return false;
		Zone = &NewZone;
		return true;
	}

	auto DWaterSubsystem::UnregisterZone(DWaterZoneComponent& Removed) -> void
	{
		if (Zone.Get() != &Removed) return;
		ReleaseWaterData();
		Zone = nullptr;
	}

	auto DWaterSubsystem::InvalidateZones() -> void
	{
		if (auto* Active = Zone.Get()) Active->Invalidate();
	}

	auto DWaterSubsystem::OnRenderSceneChanged(FSceneInterface*, FSceneInterface*) noexcept -> void
	{
		ReleaseWaterData();
		InvalidateZones();
	}

	auto DWaterSubsystem::Tick(float DeltaSeconds) noexcept -> void
	{
		Super::Tick(DeltaSeconds);
		if (auto* Active = Zone.Get()) Active->Refresh();
	}

	auto DWaterSubsystem::Deinitialize() noexcept -> void
	{
		ReleaseWaterData();
		Bodies.clear();
		Zone = nullptr;
		Super::Deinitialize();
	}
}
