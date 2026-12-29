#include "RHIBufferUploadData.h"
#include "RHICommandList.h"
#include "DynamicRHI.h"

namespace Durin
{
	namespace
	{
		auto ValidateUniformBufferLayout(const FRHIUniformBufferLayout& Layout,
			ERHIBufferLifetimeUsage Usage) -> bool
		{
			if (Usage != ERHIBufferLifetimeUsage::SingleDraw
				&& Usage != ERHIBufferLifetimeUsage::SingleFrame
				&& Usage != ERHIBufferLifetimeUsage::MultiFrame)
				return false;
			return Layout.ConstantBufferSize % 16 == 0 && (Layout.ConstantBufferSize || !Layout.Resources.empty());
		}

		auto ValidateUniformBufferReferences(const FRHIUniformBufferLayout& Layout,
			std::span<FRHIResource* const> References, const FRHIUniformBuffer* Destination = nullptr) -> bool
		{
			if (!Layout.Resources.empty() && Layout.Resources.size() != References.size()) return false;
			for (size_t Index = 0; Index < References.size(); ++Index)
			{
				const auto* Reference = References[Index];
				if (!Reference) continue;
				if (IsUniformBufferResource(Reference))
				{
					if (Layout.Resources.empty() || (Layout.Resources[Index].Type != ERHIBindingType::UniformBuffer)) return false;
					// Validate the actual ownership chain only on updates; no dependency registry.
					std::vector<const FRHIUniformBuffer*> Pending{static_cast<const FRHIUniformBuffer*>(Reference)};
					std::unordered_set<const FRHIUniformBuffer*> Visited;
					while (!Pending.empty())
					{
						const auto* Uniform = Pending.back(); Pending.pop_back();
						if (Uniform == Destination) return false;
						if (!Visited.insert(Uniform).second) continue;
						for (const auto& Child : Uniform->GetResourceTable())
							if (IsUniformBufferResource(Child.GetReference())) Pending.push_back(static_cast<const FRHIUniformBuffer*>(Child.GetReference()));
					}
				}
				if (Layout.Resources.empty()) continue;
				const auto& Member = Layout.Resources[Index];
				const auto Type = Reference->GetResourceType();
				if (IsShaderView(Type))
				{
					if (!MatchesShaderView(Reference, Member.Type)) return false;
					continue;
				}
				if (IsBufferBinding(Member.Type) || Member.Type == ERHIBindingType::StorageImage) return false;
				if (Member.Type == ERHIBindingType::Sampler && Type != ERHIResourceType::Sampler) return false;
				if (Member.Type == ERHIBindingType::Texture && Type != ERHIResourceType::Texture
					&& Type != ERHIResourceType::TextureReference) return false;
			}
			return true;
		}
	}

	auto FRHIBufferUploadData::Copy(FByteView Data)
		-> std::shared_ptr<const FRHIBufferUploadData>
	{
		return Take(FByteBuffer(Data.begin(), Data.end()));
	}

	auto FRHIBufferUploadData::Take(FByteBuffer Data)
		-> std::shared_ptr<const FRHIBufferUploadData>
	{
		require(!Data.empty());
		auto Result = std::shared_ptr<FRHIBufferUploadData>(new FRHIBufferUploadData);
		Result->Size = Data.size();
		Result->Owned = std::move(Data);
		return Result;
	}

	auto FRHIBufferUploadData::CopyTo(void* Destination) const -> void
	{
		if (Fill) Fill(SegmentOwner.get(), static_cast<std::byte*>(Destination));
		else std::memcpy(Destination, GetData().data(), Size);
	}

	auto FRHICommandListBase::CreateUniformBufferRange(const void* Data, uint32 Size) -> FRHIUniformBufferRange
	{
		require(Data);
		auto Buffer = CreateUniformBuffer({Size}, ERHIBufferLifetimeUsage::SingleFrame,
			{static_cast<const std::byte*>(Data), Size});
		return {Buffer.GetReference(), 0, Size, Buffer.GetReference()};
	}

	auto FRHICommandListBase::CreateUniformBuffer(const FRHIUniformBufferLayout& Layout,
		ERHIBufferLifetimeUsage Usage, FByteView InitialData, std::span<FRHIResource* const> References)
		-> TRefCountPtr<FRHIUniformBuffer>
	{
		require(IsRecording());
		requiref(ValidateUniformBufferLayout(Layout, Usage), "Invalid uniform buffer layout or lifetime usage.");
		require(InitialData.size() == Layout.ConstantBufferSize);
		require(ValidateUniformBufferReferences(Layout, References));
		// Resource-only tables have no backend constant allocation.
		return GDynamicRHI && Layout.ConstantBufferSize ? GDynamicRHI->RHICreateUniformBuffer(Layout, Usage, InitialData, References)
			: TRefCountPtr<FRHIUniformBuffer>(new FRHIUniformBuffer(Layout, Usage, InitialData, References));
	}

	FRHIUniformBuffer::FRHIUniformBuffer(const FRHIUniformBufferLayout& InLayout,
		ERHIBufferLifetimeUsage Usage, std::span<FRHIResource* const> References)
		: FRHIResource(ERHIResourceType::UniformBuffer), Layout(InLayout),
		LifetimeUsage(Usage)
	{
		SetResourceTable(References);
	}

	FRHIUniformBuffer::FRHIUniformBuffer(const FRHIUniformBufferLayout& InLayout,
		ERHIBufferLifetimeUsage Usage, FByteView InitialData, std::span<FRHIResource* const> References)
		: FRHIUniformBuffer(InLayout, Usage, References)
	{
		if (!InitialData.empty()) PendingData = FRHIBufferUploadData::Copy(InitialData);
		PendingReferences = ResourceTable;
	}

	auto FRHIUniformBuffer::SetResourceTable(std::span<FRHIResource* const> References) -> void
	{
		require(Layout.Resources.empty() || Layout.Resources.size() == References.size());
		ResourceTable.clear();
		for (auto* Reference : References) ResourceTable.emplace_back(Reference);
	}

	auto FRHIUniformBuffer::UpdateContents(FByteView Data, std::span<FRHIResource* const> References) -> void
	{
		require(IsExecutingRHICommands());
		PendingData = Data.empty() ? nullptr : FRHIBufferUploadData::Copy(Data);
		PendingReferences.clear();
		for (auto* Reference : References) PendingReferences.emplace_back(Reference);
	}

	auto FDynamicRHI::RHICreateUniformBuffer(const FRHIUniformBufferLayout& Layout,
		ERHIBufferLifetimeUsage Usage, FByteView InitialData, std::span<FRHIResource* const> References)
		-> TRefCountPtr<FRHIUniformBuffer>
	{
		return new FRHIUniformBuffer(Layout, Usage, InitialData, References);
	}

	auto FRHICommandListBase::UpdateUniformBuffer(FRHIUniformBuffer* Buffer,
		FByteView Data, std::span<FRHIResource* const> References)
		-> void
	{
		require(IsRecording() && Buffer && Data.size() == Buffer->GetSize());
		require(ValidateUniformBufferReferences(Buffer->GetLayout(), References, Buffer));
		Buffer->SetResourceTable(References);
		auto Upload = Data.empty() ? nullptr : FRHIBufferUploadData::Copy(Data);
		std::vector<TRefCountPtr<FRHIResource>> Owners;
		for (auto* Reference : References) Owners.emplace_back(Reference);
		EnqueueLambda(EThreadFence::Enabled, [Buffer = TRefCountPtr<FRHIUniformBuffer>(Buffer),
			Upload = std::move(Upload), Owners = std::move(Owners)]() mutable {
			std::vector<FRHIResource*> References;
			for (const auto& Owner : Owners) References.push_back(Owner.GetReference());
			Buffer->UpdateContents(Upload ? Upload->GetData() : FByteView{}, References);
			Upload.reset();
			Owners.clear();
			Buffer = nullptr;
		});
	}

}
