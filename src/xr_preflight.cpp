#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

extern "C" __declspec(dllimport) int __cdecl T4kCheckXr();

namespace {

int checkSteamVrSystem(XrInstance instance) {
    XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
    if (XR_FAILED(xrGetInstanceProperties(instance, &properties)) ||
        std::strcmp(properties.runtimeName, "SteamVR/OpenXR") != 0) return 1;

    XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    if (XR_FAILED(xrGetSystem(instance, &systemInfo, &system))) return 2;

    PFN_xrVoidFunction getRequirements = nullptr;
    if (XR_FAILED(xrGetInstanceProcAddr(instance, "xrGetD3D11GraphicsRequirementsKHR", &getRequirements)) ||
        !getRequirements) return 1;
    XrGraphicsRequirementsD3D11KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    if (XR_FAILED(reinterpret_cast<PFN_xrGetD3D11GraphicsRequirementsKHR>(getRequirements)(
                    instance, system, &requirements))) return 1;

    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapterByLuid(requirements.adapterLuid, IID_PPV_ARGS(&adapter)))) return 1;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        &requirements.minFeatureLevel, 1, D3D11_SDK_VERSION, &device, nullptr, nullptr))) return 1;
    std::puts("SteamVR headset and graphics adapter verified without creating a scene.");
    return 0;
}

int checkSteamVr() {
    XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strcpy(create.applicationInfo.applicationName, "Tempest 4000 OpenXR");
    create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    const char* extensions[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
    create.enabledExtensionCount = 1;
    create.enabledExtensionNames = extensions;
    XrInstance instance = XR_NULL_HANDLE;
    if (XR_FAILED(xrCreateInstance(&create, &instance))) return 1;
    const int result = checkSteamVrSystem(instance);
    xrDestroyInstance(instance);
    return result;
}

}  // namespace

int main(int argc, char** argv) {
    SetErrorMode(SEM_NOGPFAULTERRORBOX);
    if (argc == 2 && std::strcmp(argv[1], "--steamvr-system-only") == 0) return checkSteamVr();
    return T4kCheckXr();
}
