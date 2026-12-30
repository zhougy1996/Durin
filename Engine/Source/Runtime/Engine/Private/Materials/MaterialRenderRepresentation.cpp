#include "Materials/MaterialRenderTypes.h"
#include "MaterialPreshaderValidation.h"
#include "RHITextureReference.h"
#include "RenderResource.h"
#include "Texture/Texture.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialUniformInputs.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	struct FMaterialRenderRepresentation::FStorage
	{
		FUniformProgram Program;
		FByteBuffer UniformPayload;
		std::vector<FMaterialRenderTexture> Resources;
	};

	static auto BindTexture(FMaterialRenderTexture& Binding, const FMaterialTextureValue& Texture) -> void
	{
		Binding = {Texture.TextureReference, {}, Texture.Dimension, Texture.TextureFallback};
		if (const auto* Asset = Texture.Texture.Get())
		{
			CheckRenderingThread();
			if (const auto* Resource = Asset->GetResource())
			{
				Binding.Reference = Asset->GetTextureReferenceRHI();
				if (Texture.SamplerSource == ESamplerSourceMode::FromTextureAsset)
					Binding.Sampler = Resource->GetSamplerStateRHI();
			}
		}
		// An external reference has no asset sampler. Its implicit source is shared wrap.
		if (Binding.Reference && !Binding.Sampler)
			Binding.Sampler = FTextureResource::GetOrCreateSamplerState(Texture.SamplerSource == ESamplerSourceMode::SharedClamp
				? FRHISamplerDesc::LinearClamp() : FRHISamplerDesc::LinearRepeat());
	}

	FMaterialRenderRepresentation::FMaterialRenderRepresentation()
	{
		static const auto Empty = std::make_shared<const FStorage>(FStorage{
			nullptr,
			FByteBuffer(MaterialUniformHeaderBytes, std::byte{0}), {}});
		Storage = Empty;
	}

	auto FUniformExpressionSet::Evaluate(FUniformProgram Expressions,
		const FMaterialUniformInputs& Parameters, FMaterialRenderRepresentation& Out) -> bool
	{
		Out = {};
		if (!Expressions || !Parameters.IsCompleteFor(*Expressions)) return false;
		const auto& Layout = Expressions->Layout;
		auto Data = std::make_shared<FMaterialRenderRepresentation::FStorage>();
		Data->UniformPayload.resize(Layout.UniformPayloadSize);
		const auto Outputs = std::span(Data->UniformPayload).subspan(MaterialUniformHeaderBytes);

		// Only the zero-filled output snapshot survives evaluation. Scratch is write-before-read.
		using FLanes = std::array<float, 4>;
		const auto Count = Expressions->Preshader.ScratchSlots;
		std::array<FLanes, 32> Local;
		std::unique_ptr<FLanes[]> Spill;
		if (Count > Local.size()) Spill = std::make_unique_for_overwrite<FLanes[]>(Count);
		std::span<FLanes> Scratch(Spill ? Spill.get() : Local.data(), Count);
		if (!Expressions->RunPreshader(Parameters.GetNumeric(), Outputs, Scratch)) return false;
		auto& Bindings = Data->Resources;
		Bindings.resize(Layout.Resources.size());
		for (size_t I = 0; I < Bindings.size(); ++I) Bindings[I].Dimension = Layout.Resources[I];
		const auto& Textures = Parameters.GetTextures();
		for (size_t I = 0; I < Textures.size(); ++I)
			if (Textures[I]) BindTexture(Bindings[Expressions->TextureParameters[I].ResourceIndex], *Textures[I]);
		Data->Program = std::move(Expressions);
		Out.Storage = std::move(Data);
		return true;
	}

	auto FMaterialRenderRepresentation::GetLayout() const
		-> const FMaterialRenderLayout&
	{
		return Storage->Program ? Storage->Program->Layout : GetEmptyMaterialRenderLayout();
	}

	auto FMaterialRenderRepresentation::GetUniformPayload() const
		-> FByteView
	{
		return Storage->UniformPayload;
	}

	auto FMaterialRenderRepresentation::GetResources() const
		-> std::span<const FMaterialRenderTexture>
	{
		return Storage->Resources;
	}
}
