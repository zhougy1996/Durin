#include "Renderers/SceneViewState.h"

#include "RendererModule.h"
#include "SceneViewStateReference.h"
#include "DObject/ObjectKey.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/World.h"
#include "Materials/MaterialInstance.h"
#include "Threading/RunnableThread.h"
#include "RenderingThread.h"

namespace Durin
{
	// This owner lives on the game thread. The registry exclusively owns the corresponding GPU history.
	class FRendererViewState final : public FSceneViewStateInterface
	{
	public:
		explicit FRendererViewState(FSceneViewStateOwner InHistory) : History(std::move(InHistory)) {}

		auto GetId() const -> FSceneViewStateId override { return History.GetId(); }

		auto OnStartPostProcessing(const DWorld* Owner) -> void override
		{
			CheckGameThread();
			const FObjectKey Key(Owner);
			if (World != Key)
			{
				ClearMIDPool();
				World = Key;
			}
			MIDUsedCount = 0;
		}

		auto ClearMIDPool() -> void override
		{
			CheckGameThread();
			MIDPool.clear();
			MIDUsedCount = 0;
		}

		auto GetReusableMID(DMaterialInterface& Source) -> DMaterialInstanceDynamic* override
		{
			CheckGameThread();
			const auto Program = Source.GetGameThreadShaderMap();
			if (!Program) return nullptr;
			auto* Dynamic = Cast<DMaterialInstanceDynamic>(&Source);
			auto* Parent = Dynamic ? Dynamic->GetParent() : &Source;
			if (MIDUsedCount == MIDPool.size()) MIDPool.emplace_back();
			auto& Slot = MIDPool[MIDUsedCount];
			if (!Slot.Instance || Slot.Instance->GetParent() != Parent || Slot.Program.lock() != Program)
			{
				Slot.Instance = DMaterialInstanceDynamic::Create(Parent);
				Slot.Program = Program;
			}
			else Slot.Instance->ClearParameterValues();
			if (!Slot.Instance || (Dynamic && !Slot.Instance->CopyInterpParameters(*Dynamic))) return nullptr;
			++MIDUsedCount;
			return Slot.Instance.Get();
		}
	private:
		struct FSlot
		{
			TStrongObjectPtr<DMaterialInstanceDynamic> Instance;
			std::weak_ptr<const FMaterialShaderMap> Program;
		};

		FSceneViewStateOwner History;
		FObjectKey World;
		std::vector<FSlot> MIDPool;
		size_t MIDUsedCount = 0;
	};

	auto FRendererModule::AllocateViewState() -> std::unique_ptr<FSceneViewStateInterface>
	{
		auto History = CreateViewState();
		if (!History) return {};
		return std::make_unique<FRendererViewState>(std::move(History));
	}

	namespace
	{
		auto MatricesEqual(const FMatrix& Left, const FMatrix& Right) -> bool
		{
			for (uint32 Column = 0; Column < 4; ++Column)
				for (uint32 Row = 0; Row < 4; ++Row)
					if (Left[Column][Row] != Right[Column][Row])
						return false;
			return true;
		}

		auto IsHistoryInvalidating(ESceneViewDiscontinuity Causes) -> bool
		{
			return Causes != ESceneViewDiscontinuity::None;
		}
	} // namespace

	auto FVolumetricCloudViewHistory::CanReproject(uint64 PolicyKey, uint64 CloudKey, uint32 Width, uint32 Height) const -> bool
	{
		return CommittedTexture != nullptr && CommittedPolicyKey == PolicyKey
			   && CommittedCloudKey == CloudKey
			   && CommittedTexture->GetSizeX() == Width
			   && CommittedTexture->GetSizeY() == Height;
	}

	auto FVolumetricCloudViewHistory::Publish(FTextureRHIRef Texture, uint64 PolicyKey, uint64 CloudKey) -> void
	{
		check(IsInRenderingThread());
		check(Pending.has_value());
		Committed = std::move(Pending);
		Pending.reset();
		LastSuccessfulRenderFrame = PendingRenderFrame;
		PendingInvalidation = ESceneViewDiscontinuity::None;
		if (SuccessfulSequence != std::numeric_limits<uint64>::max())
			++SuccessfulSequence;
		if (Texture) SpareTexture = std::move(CommittedTexture);
		else SpareTexture = nullptr;
		CommittedTexture = std::move(Texture);
		CommittedPolicyKey = PolicyKey;
		CommittedCloudKey = CloudKey;
	}

	auto FVolumetricCloudViewHistory::Abort() -> void
	{
		check(IsInRenderingThread());
		Pending.reset();
	}

	auto FVolumetricCloudViewHistory::Reset() -> void
	{
		CommittedPolicyKey = 0;
		CommittedCloudKey = 0;
		CommittedTexture = nullptr;
		SpareTexture = nullptr;
	}

	auto FVolumetricCloudViewHistory::GetRetainedBytes() const -> uint64
	{
		auto Bytes = [](const FTextureRHIRef& Texture) -> uint64 {
			return Texture != nullptr ? static_cast<uint64>(Texture->GetSizeX()) * Texture->GetSizeY() * 8ull : 0;
		};
		return Bytes(CommittedTexture) + Bytes(SpareTexture);
	}

	auto FVolumetricCloudViewHistory::Begin(
		const FSceneViewTemporalMetadata& Current,
		uint64 RenderFrame,
		bool bDiscardHistory
	) -> FSceneViewTemporalContext
	{
		check(IsInRenderingThread());
		FSceneViewTemporalContext Context;
		Context.OutputWidth = Current.OutputWidth;
		Context.OutputHeight = Current.OutputHeight;
		Context.RenderFrame = RenderFrame;
		Context.SuccessfulSequence = SuccessfulSequence;
		if (IsSubmissionActive())
		{
			Context.Discontinuities =
				ESceneViewDiscontinuity::DuplicateSubmission;
			return Context;
		}

		Pending = Current;
		PendingRenderFrame = RenderFrame;
		if (bDiscardHistory)
			PendingInvalidation |=
				ESceneViewDiscontinuity::ExplicitCameraCut;
		Context.Discontinuities = PendingInvalidation;

		if (!Committed)
		{
			Context.Discontinuities |= ESceneViewDiscontinuity::FirstUse;
		}
		else
		{
			Context.PreviousViewProjectionMatrix = Committed->ViewProjectionMatrix;
			Context.PreviousRenderFrame =
				LastSuccessfulRenderFrame;
			Context.FrameGap = RenderFrame >= LastSuccessfulRenderFrame ? RenderFrame - LastSuccessfulRenderFrame : std::numeric_limits<uint64>::max();
			if (Context.FrameGap > SceneViewStateInactiveFrameThreshold)
				Context.Discontinuities |=
					ESceneViewDiscontinuity::InactiveGapExpiry;
			if (Committed->Scene != Current.Scene)
				Context.Discontinuities |= ESceneViewDiscontinuity::SceneChange;
			if (Committed->OutputWidth != Current.OutputWidth
				|| Committed->OutputHeight != Current.OutputHeight)
				Context.Discontinuities |=
					ESceneViewDiscontinuity::OutputExtentChange;
			if (Committed->ViewRect != Current.ViewRect)
				Context.Discontinuities |=
					ESceneViewDiscontinuity::ViewportRectChange;
			if (!MatricesEqual(
					Committed->ProjectionMatrix, Current.ProjectionMatrix
				))
				Context.Discontinuities |=
					ESceneViewDiscontinuity::ProjectionChange;

		}

		Context.bHistoryValid = Committed.has_value()
								&& !IsHistoryInvalidating(Context.Discontinuities);
		return Context;
	}

	auto FVolumetricCloudViewHistory::Invalidate(ESceneViewDiscontinuity Cause) -> void
	{
		check(IsInRenderingThread());
		PendingInvalidation |= Cause;
		Reset();
	}

	auto FSceneViewStateRegistry::Add(FSceneViewStateId Id) -> bool
	{
		check(IsInRenderingThread());
		if (!Id.IsValid())
			return false;
		return States.try_emplace(Id).second;
	}

	auto FSceneViewStateRegistry::Remove(FSceneViewStateId Id) -> bool
	{
		check(IsInRenderingThread());
		return States.erase(Id) == 1;
	}

	auto FSceneViewStateRegistry::Find(FSceneViewStateId Id) -> FSceneViewState*
	{
		check(IsInRenderingThread());
		const auto Iterator = States.find(Id);
		return Iterator != States.end() ? &Iterator->second : nullptr;
	}

	auto FSceneViewStateRegistry::Invalidate(
		FSceneViewStateId Id,
		ESceneViewDiscontinuity Cause
	) -> bool
	{
		if (FSceneViewState* State = Find(Id))
		{
			State->Invalidate(Cause);
			return true;
		}
		return false;
	}

	auto FSceneViewStateRegistry::InvalidateAll(
		ESceneViewDiscontinuity Cause
	) -> void
	{
		check(IsInRenderingThread());
		for (auto& [Id, State] : States)
		{
			(void)Id;
			State.Invalidate(Cause);
		}
	}

	auto FSceneViewStateRegistry::ReleaseAll() -> size_t
	{
		check(IsInRenderingThread());
		const size_t Count = States.size();
		States.clear();
		return Count;
	}

	auto BuildSceneViewTemporalMetadata(
		const FSceneView& View,
		const FScene* Scene,
		uint32 OutputWidth,
		uint32 OutputHeight
	) -> FSceneViewTemporalMetadata
	{
		return {
			.ProjectionMatrix = View.ProjectionMatrix,
			.ViewProjectionMatrix = View.ViewProjectionMatrix,
			.ViewRect = View.ViewRect,
			.OutputWidth = OutputWidth,
			.OutputHeight = OutputHeight,
			.Scene = Scene,
		};
	}
} // namespace Durin
