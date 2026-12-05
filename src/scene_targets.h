#pragma once

#include <d3d11.h>
#include <wrl/client.h>

inline void clearSceneTargets(ID3D11DeviceContext* context, ID3D11Texture2D* backBuffer) {
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> color;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(1, &color, &depth);
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    if (color) color->GetResource(&resource);
    const bool matchesBackBuffer = resource.Get() == backBuffer;
    if (matchesBackBuffer) {
        constexpr float black[]{0, 0, 0, 1};
        context->ClearRenderTargetView(color.Get(), black);
    }
    if (depth) context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH, 1, 0);
}
