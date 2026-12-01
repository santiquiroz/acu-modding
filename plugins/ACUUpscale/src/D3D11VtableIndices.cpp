#define CINTERFACE
#define D3D11_NO_HELPERS
#include <d3d11_1.h>

#include "D3D11VtableIndices.h"

#define D3D11_VTABLE_INDEX(method) (offsetof(ID3D11DeviceContextVtbl, method) / sizeof(void*))
#define D3D11_VTABLE_INDEX1(method) (offsetof(ID3D11DeviceContext1Vtbl, method) / sizeof(void*))

namespace D3D11VtableIndices
{
const size_t VSSetConstantBuffers = D3D11_VTABLE_INDEX(VSSetConstantBuffers);
const size_t PSSetShaderResources = D3D11_VTABLE_INDEX(PSSetShaderResources);
const size_t PSSetShader = D3D11_VTABLE_INDEX(PSSetShader);
const size_t DrawIndexed = D3D11_VTABLE_INDEX(DrawIndexed);
const size_t Draw = D3D11_VTABLE_INDEX(Draw);
const size_t Map = D3D11_VTABLE_INDEX(Map);
const size_t Unmap = D3D11_VTABLE_INDEX(Unmap);
const size_t PSSetConstantBuffers = D3D11_VTABLE_INDEX(PSSetConstantBuffers);
const size_t DrawIndexedInstanced = D3D11_VTABLE_INDEX(DrawIndexedInstanced);
const size_t DrawInstanced = D3D11_VTABLE_INDEX(DrawInstanced);
const size_t DrawIndexedInstancedIndirect = D3D11_VTABLE_INDEX(DrawIndexedInstancedIndirect);
const size_t DrawInstancedIndirect = D3D11_VTABLE_INDEX(DrawInstancedIndirect);
const size_t OMSetRenderTargets = D3D11_VTABLE_INDEX(OMSetRenderTargets);
const size_t OMSetRenderTargetsAndUnorderedAccessViews = D3D11_VTABLE_INDEX(OMSetRenderTargetsAndUnorderedAccessViews);
const size_t Dispatch = D3D11_VTABLE_INDEX(Dispatch);
const size_t RSSetViewports = D3D11_VTABLE_INDEX(RSSetViewports);
const size_t CopySubresourceRegion = D3D11_VTABLE_INDEX(CopySubresourceRegion);
const size_t CopyResource = D3D11_VTABLE_INDEX(CopyResource);
const size_t UpdateSubresource = D3D11_VTABLE_INDEX(UpdateSubresource);
const size_t UpdateSubresource1 = D3D11_VTABLE_INDEX1(UpdateSubresource1);
const size_t ClearRenderTargetView = D3D11_VTABLE_INDEX(ClearRenderTargetView);
const size_t ClearDepthStencilView = D3D11_VTABLE_INDEX(ClearDepthStencilView);
const size_t ResolveSubresource = D3D11_VTABLE_INDEX(ResolveSubresource);
const size_t ExecuteCommandList = D3D11_VTABLE_INDEX(ExecuteCommandList);
const size_t CSSetShaderResources = D3D11_VTABLE_INDEX(CSSetShaderResources);
const size_t CSSetUnorderedAccessViews = D3D11_VTABLE_INDEX(CSSetUnorderedAccessViews);
const size_t FinishCommandList = D3D11_VTABLE_INDEX(FinishCommandList);
}