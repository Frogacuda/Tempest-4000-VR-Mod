#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "scene_targets.h"
#include "gamepad_input.h"

namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
constexpr auto stereo = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;

template<class... Args>
void log(const char* format, Args... args) {
    if (auto* file = std::fopen("t4k-openxr.log", "a")) {
        std::fprintf(file, format, args...);
        std::fclose(file);
    }
}

struct TrackingSessionLost : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void check(XrResult result, const char* name) {
    if (XR_SUCCEEDED(result)) return;
    log("%s returned %d.\n", name, result);
    if (result == XR_ERROR_INSTANCE_LOST || result == XR_ERROR_SESSION_LOST || result == XR_ERROR_RUNTIME_UNAVAILABLE)
        throw TrackingSessionLost(name);
    throw std::runtime_error(name);
}

XrGraphicsRequirementsD3D11KHR graphicsRequirements(XrInstance instance, XrSystemId system) {
    PFN_xrVoidFunction function = nullptr;
    check(xrGetInstanceProcAddr(instance, "xrGetD3D11GraphicsRequirementsKHR", &function), "Resolve D3D11 requirements");
    const auto getRequirements = reinterpret_cast<PFN_xrGetD3D11GraphicsRequirementsKHR>(function);
    XrGraphicsRequirementsD3D11KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    check(getRequirements(instance, system, &requirements), "Read D3D11 requirements");
    return requirements;
}

struct Eye {
    XrSwapchain chain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> images;
    uint32_t index = 0;
    bool acquired = false;
    bool ready = false;

    bool prepare() {
        if (!acquired) {
            XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            check(xrAcquireSwapchainImage(chain, &acquire, &index), "Acquire eye image");
            acquired = true;
        }
        if (!ready) {
            XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait.timeout = 1'000'000;
            const auto result = xrWaitSwapchainImage(chain, &wait);
            if (result == XR_TIMEOUT_EXPIRED) return false;
            check(result, "Wait for eye image");
            ready = true;
        }
        return true;
    }

    void release() {
        XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        check(xrReleaseSwapchainImage(chain, &release), "Release eye image");
        acquired = ready = false;
    }
};

void applyPose(float* view, const XrPosef& pose) {
    const auto [x, y, z, w] = pose.orientation;
    const float q = 2.0f / (x*x + y*y + z*z + w*w);
    const float invRotation[3][3]{
        {1-q*(y*y+z*z), q*(x*y+w*z), q*(x*z-w*y)},
        {q*(x*y-w*z), 1-q*(x*x+z*z), q*(y*z+w*x)},
        {q*(x*z+w*y), q*(y*z-w*x), 1-q*(x*x+y*y)},
    };
    const float position[3]{pose.position.x, pose.position.y, pose.position.z};
    // Native view is row-major, with translation in the fourth column.
    float original[16];
    std::memcpy(original, view, sizeof(original));
    for (unsigned row = 0; row < 3; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            view[4*row + column] = 0;
            for (unsigned axis = 0; axis < 3; ++axis) {
                const float value = original[4*axis + column] - (column == 3 ? position[axis] : 0);
                view[4*row + column] += invRotation[row][axis] * value;
            }
        }
    }
}

struct Frustum {
    float scaleX;
    float centerX;
    float scaleY;
    float centerY;
};

Frustum frustumFor(const XrFovf& fov) {
    const float left = std::tan(fov.angleLeft), right = std::tan(fov.angleRight);
    const float bottom = std::tan(fov.angleDown), top = std::tan(fov.angleUp);
    return {2 / (right - left), (right + left) / (right - left),
            2 / (top - bottom), (top + bottom) / (top - bottom)};
}

void applyFrustum(float* projection, const Frustum& frustum) {
    // Preserve the game's depth mapping and w = -z.
    projection[0] = frustum.scaleX;
    projection[2] = frustum.centerX;
    projection[5] = frustum.scaleY;
    projection[6] = frustum.centerY;
}

struct HudCamera {
    std::array<std::array<float, 16>, 2> views{};
    std::array<bool, 2> ready{};
    std::array<float, 16> saved{};
    float* active = nullptr;

    void prepare(const float* nativeView, const XrPosef& pose, unsigned eye) {
        auto& view = views[eye];
        std::memcpy(view.data(), nativeView, sizeof(view));
        // Position the score plane independently of the gameplay camera.
        view[7] = 0;
        view[11] = -1.6f;
        applyPose(view.data(), pose);
        ready[eye] = true;
    }

    void begin(unsigned char* renderer, unsigned eye) {
        if (!renderer || eye >= ready.size() || !ready[eye] || active) return;
        active = reinterpret_cast<float*>(renderer + 0x2B38);
        std::memcpy(saved.data(), active, sizeof(saved));
        std::memcpy(active, views[eye].data(), sizeof(saved));
    }

    void end() {
        if (!active) return;
        std::memcpy(active, saved.data(), sizeof(saved));
        active = nullptr;
    }
};

HudCamera hudCamera;

GamepadInput& gamepad() {
    static GamepadInput input;
    return input;
}

struct XrGamepad {
    enum Control { Fire, Back, Menu, Leave, Pause, Recenter, Jump, Steer, Camera, SteerTouch, CameraTouch, Count };
    XrActionSet set = XR_NULL_HANDLE;
    std::array<XrAction, Count> actions{};
    bool attached = false;

    void attach(XrInstance instance, XrSession session) {
        XrActionSetCreateInfo setInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
        std::strcpy(setInfo.actionSetName, "gamepad");
        std::strcpy(setInfo.localizedActionSetName, "Tempest 4000 Controls");
        check(xrCreateActionSet(instance, &setInfo, &set), "Create OpenXR gamepad action set");
        const char* names[]{"fire", "back", "menu", "leave", "pause", "recenter", "jump", "steer",
            "camera", "steer_touch", "camera_touch"};
        const char* labels[]{"Fire / Confirm", "Back / SuperZapper", "Menu", "Quit from Pause",
            "Pause / Resume", "Recenter", "Jump", "Steer / Navigate", "Pause Camera",
            "Steering Pad Contact", "Camera Pad Contact"};
        for (unsigned i = 0; i < actions.size(); ++i) {
            XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
            std::strcpy(info.actionName, names[i]);
            std::strcpy(info.localizedActionName, labels[i]);
            info.actionType = i == Jump ? XR_ACTION_TYPE_FLOAT_INPUT :
                (i == Steer || i == Camera ? XR_ACTION_TYPE_VECTOR2F_INPUT : XR_ACTION_TYPE_BOOLEAN_INPUT);
            check(xrCreateAction(set, &info, &actions[i]), "Create OpenXR gamepad action");
        }
        constexpr const char* left = "/user/hand/left/input/";
        constexpr const char* right = "/user/hand/right/input/";
        struct Binding { Control control; const char* hand; const char* component; };
        const auto suggest = [&](const char* profile, std::initializer_list<Binding> defaults) {
            std::vector<XrActionSuggestedBinding> bindings;
            for (const auto& item : defaults) {
                XrPath path = XR_NULL_PATH;
                const auto name = std::string(item.hand) + item.component;
                check(xrStringToPath(instance, name.c_str(), &path), "Build controller binding path");
                bindings.push_back({actions[item.control], path});
            }
            XrInteractionProfileSuggestedBinding info{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            check(xrStringToPath(instance, profile, &info.interactionProfile), "Build controller profile path");
            info.countSuggestedBindings = uint32_t(bindings.size());
            info.suggestedBindings = bindings.data();
            const auto result = xrSuggestInteractionProfileBindings(instance, &info);
            log("OpenXR gamepad profile %s, %u bindings, result %d.\n", profile, info.countSuggestedBindings, result);
        };
        suggest("/interaction_profiles/oculus/touch_controller", {
            {Fire,right,"a/click"}, {Back,right,"b/click"}, {Menu,left,"x/click"}, {Leave,left,"y/click"},
            {Pause,right,"thumbstick/click"}, {Recenter,left,"thumbstick/click"}, {Jump,right,"trigger/value"},
            {Steer,left,"thumbstick"}, {Camera,right,"thumbstick"}});
        suggest("/interaction_profiles/valve/index_controller", {
            {Fire,right,"a/click"}, {Back,right,"b/click"}, {Menu,left,"a/click"}, {Leave,left,"b/click"},
            {Pause,right,"thumbstick/click"}, {Recenter,left,"thumbstick/click"}, {Jump,right,"trigger/value"},
            {Steer,left,"thumbstick"}, {Camera,right,"thumbstick"}});
        suggest("/interaction_profiles/htc/vive_controller", {
            {Fire,right,"trackpad/click"}, {Back,left,"trackpad/click"}, {Menu,right,"squeeze/click"},
            {Leave,left,"menu/click"}, {Pause,right,"menu/click"}, {Recenter,left,"squeeze/click"},
            {Jump,right,"trigger/value"}, {Steer,left,"trackpad"}, {Camera,right,"trackpad"},
            {SteerTouch,left,"trackpad/touch"}, {CameraTouch,right,"trackpad/touch"}});
        XrSessionActionSetsAttachInfo info{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        info.countActionSets = 1;
        info.actionSets = &set;
        check(xrAttachSessionActionSets(session, &info), "Attach OpenXR gamepad actions");
        attached = true;
    }

    void sync(XrSession session, bool focused) {
        XINPUT_GAMEPAD value{};
        bool active = false;
        XrActiveActionSet selected{set, XR_NULL_PATH};
        XrActionsSyncInfo info{XR_TYPE_ACTIONS_SYNC_INFO};
        info.countActiveActionSets = 1;
        info.activeActionSets = &selected;
        if (attached && focused && xrSyncActions(session, &info) == XR_SUCCESS) {
            XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};
            constexpr WORD buttons[]{XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
                XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_BACK};
            const auto button = [&](Control control) {
                get.action = actions[control];
                XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
                if (XR_FAILED(xrGetActionStateBoolean(session, &get, &state))) state.isActive = XR_FALSE;
                active |= state.isActive != XR_FALSE;
                return state;
            };
            for (unsigned i = 0; i < std::size(buttons); ++i) {
                const auto state = button(static_cast<Control>(i));
                if (state.isActive && state.currentState) value.wButtons |= buttons[i];
            }
            const auto stick = [&](Control control, Control touch, SHORT& x, SHORT& y) {
                const auto contact = button(touch);
                get.action = actions[control];
                XrActionStateVector2f state{XR_TYPE_ACTION_STATE_VECTOR2F};
                if (XR_FAILED(xrGetActionStateVector2f(session, &get, &state)) || !state.isActive) return;
                active = true;
                if (contact.isActive && !contact.currentState) return;
                x = SHORT(std::clamp(state.currentState.x, -1.0f, 1.0f) * 32767);
                y = SHORT(std::clamp(state.currentState.y, -1.0f, 1.0f) * 32767);
            };
            stick(Steer, SteerTouch, value.sThumbLX, value.sThumbLY);
            stick(Camera, CameraTouch, value.sThumbRX, value.sThumbRY);
            get.action = actions[Jump];
            XrActionStateFloat jump{XR_TYPE_ACTION_STATE_FLOAT};
            if (XR_SUCCEEDED(xrGetActionStateFloat(session, &get, &jump)) && jump.isActive) {
                active = true;
                value.bRightTrigger = BYTE(std::clamp(jump.currentState, 0.0f, 1.0f) * 255);
            }
        }
        gamepad().setVr(value, active);
    }
};

struct DirectOpenXr {
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace space = XR_NULL_HANDLE;
    XrSpace local = XR_NULL_HANDLE;
    XrSpace stage = XR_NULL_HANDLE;
    XrSpace head = XR_NULL_HANDLE;
    XrReferenceSpaceType recenterSpace = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XrSessionState sessionState = XR_SESSION_STATE_UNKNOWN;
    XrGamepad xrGamepad;
    std::array<Eye, 2> eyes;
    std::array<XrView, 2> views{{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}}};
    std::array<Frustum, 2> frusta{};
    std::array<float, 16> overlayMatrix{};
    std::array<XrCompositionLayerProjectionView, 2> layers{};
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> source;
    D3D11_TEXTURE2D_DESC sourceDesc{};
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    Clock::time_point nextInit{};
    XrDuration gameplayFramePeriod = 0;
    bool running = false;
    bool begun = false;
    bool rendering = false;
    bool disabled = false;
    unsigned copied = 0;
    bool submittedFirstFrame = false;
    bool loggedUnavailable = false;
    bool recenterPending = true;
    bool recenterDown = false;
    bool firstVisible = true;
    Clock::time_point nextOriginCheck{};
    std::set<std::pair<XrTime, XrReferenceSpaceType>> originChanges;

    bool findSystem() {
        if (system != XR_NULL_SYSTEM_ID) return true;
        if (!instance) {
            XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
            std::strcpy(create.applicationInfo.applicationName, "Tempest 4000 OpenXR");
            create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
            const char* extensions[]{XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
            create.enabledExtensionCount = 1;
            create.enabledExtensionNames = extensions;
            check(xrCreateInstance(&create, &instance), "Create Win32 OpenXR instance");
            XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
            check(xrGetInstanceProperties(instance, &properties), "Read runtime");
            log("Win32 OpenXR runtime: %s.\n", properties.runtimeName);
        }
        XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
        systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        const auto systemResult = xrGetSystem(instance, &systemInfo, &system);
        if (systemResult == XR_ERROR_FORM_FACTOR_UNAVAILABLE) {
            if (!loggedUnavailable) log("Waiting for a headset. Desktop rendering continues.\n");
            loggedUnavailable = true;
            return false;
        }
        check(systemResult, "Find headset");
        log("Found headset system.\n");
        return true;
    }

    void chooseSize(UINT* rendererSize, UINT* bufferSize) {
        if (disabled || !findSystem()) return;
        std::array<XrViewConfigurationView, 2> sizes{{{XR_TYPE_VIEW_CONFIGURATION_VIEW},
                                                        {XR_TYPE_VIEW_CONFIGURATION_VIEW}}};
        uint32_t count = 0;
        check(xrEnumerateViewConfigurationViews(instance, system, stereo, uint32_t(sizes.size()), &count, sizes.data()),
              "Read runtime eye sizes");
        if (count != sizes.size()) throw std::runtime_error("Expected two OpenXR eye sizes");
        XrSystemProperties limits{XR_TYPE_SYSTEM_PROPERTIES};
        check(xrGetSystemProperties(instance, system, &limits), "Read runtime target limits");
        const auto width = std::min({std::max(sizes[0].recommendedImageRectWidth, sizes[1].recommendedImageRectWidth),
            sizes[0].maxImageRectWidth, sizes[1].maxImageRectWidth, limits.graphicsProperties.maxSwapchainImageWidth,
            UINT(D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)});
        const auto height = std::min({std::max(sizes[0].recommendedImageRectHeight, sizes[1].recommendedImageRectHeight),
            sizes[0].maxImageRectHeight, sizes[1].maxImageRectHeight, limits.graphicsProperties.maxSwapchainImageHeight,
            UINT(D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)});
        if (!width || !height) throw std::runtime_error("Invalid runtime eye dimensions");
        log("OpenXR recommends %ux%u / %ux%u. Native targets: %ux%u (previous %ux%u).\n",
            sizes[0].recommendedImageRectWidth, sizes[0].recommendedImageRectHeight,
            sizes[1].recommendedImageRectWidth, sizes[1].recommendedImageRectHeight,
            width, height, bufferSize[0], bufferSize[1]);
        bufferSize[0] = rendererSize[0] = width;
        bufferSize[1] = rendererSize[1] = height;
    }

    void createSession(ID3D11Device* device) {
        XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
        binding.device = device;
        XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
        sessionInfo.next = &binding;
        sessionInfo.systemId = system;
        check(xrCreateSession(instance, &sessionInfo, &session), "Create headset session on game device");
    }

    bool initialize(IDXGISwapChain* swapchain) {
        if (Clock::now() < nextInit) return false;
        nextInit = Clock::now() + std::chrono::seconds(2);
        if (!findSystem()) return false;
        ComPtr<ID3D11Device> device;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC adapterDesc{};
        if (FAILED(swapchain->GetDevice(IID_PPV_ARGS(&device))) || FAILED(device.As(&dxgi)) ||
            FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&adapterDesc))) {
            throw std::runtime_error("Read the game's D3D11 adapter");
        }
        const auto requirements = graphicsRequirements(instance, system);
        if (adapterDesc.AdapterLuid.HighPart != requirements.adapterLuid.HighPart ||
            adapterDesc.AdapterLuid.LowPart != requirements.adapterLuid.LowPart ||
            device->GetFeatureLevel() < requirements.minFeatureLevel) {
            throw std::runtime_error("The game device does not meet the OpenXR adapter or feature level requirements");
        }
        log("Native D3D11 adapter satisfies the OpenXR graphics requirements.\n");
        createSession(device.Get());
        log("Created headset session on the native game device.\n");
        try {
            xrGamepad.attach(instance, session);
        } catch (const std::exception& error) {
            log("OpenXR controllers unavailable: %s.\n", error.what());
        }
        device->GetImmediateContext(&context);
        XrReferenceSpaceCreateInfo reference{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        reference.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        reference.poseInReferenceSpace.orientation.w = 1;
        check(xrCreateReferenceSpace(session, &reference, &local), "Create local tracking space");
        space = local;
        reference.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
        if (XR_FAILED(xrCreateReferenceSpace(session, &reference, &stage))) stage = XR_NULL_HANDLE;
        reference.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        check(xrCreateReferenceSpace(session, &reference, &head), "Create head tracking space");
        return true;
    }

    void configureEyes(const D3D11_TEXTURE2D_DESC& desc) {
        for (auto& eye : eyes) {
            if (eye.chain) check(xrDestroySwapchain(eye.chain), "Destroy resized eye swapchain");
            eye = {};
        }
        if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1 ||
            desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) {
            throw std::runtime_error("Unsupported native swapchain texture format");
        }
        uint32_t count = 0;
        check(xrEnumerateSwapchainFormats(session, 0, &count, nullptr), "Count eye formats");
        std::vector<int64_t> formats(count);
        check(xrEnumerateSwapchainFormats(session, count, &count, formats.data()), "Read eye formats");
        const auto format = std::find(formats.begin(), formats.end(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) != formats.end()
            ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        if (std::find(formats.begin(), formats.end(), format) == formats.end()) {
            throw std::runtime_error("Runtime has no copy-compatible RGBA8 eye texture");
        }
        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format = format;
        info.width = desc.Width;
        info.height = desc.Height;
        info.sampleCount = info.faceCount = info.arraySize = info.mipCount = 1;
        for (auto& eye : eyes) {
            check(xrCreateSwapchain(session, &info, &eye.chain), "Create eye swapchain");
            check(xrEnumerateSwapchainImages(eye.chain, 0, &count, nullptr), "Count eye images");
            eye.images.resize(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
            check(xrEnumerateSwapchainImages(eye.chain, count, &count,
                reinterpret_cast<XrSwapchainImageBaseHeader*>(eye.images.data())), "Read eye images");
        }
        sourceDesc = desc;
        log("Eye swapchains: %ux%u, DXGI format %u.\n", info.width, info.height, unsigned(format));
    }

    bool poll() {
        for (;;) {
            XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
            const auto result = xrPollEvent(instance, &event);
            if (result == XR_EVENT_UNAVAILABLE) return true;
            check(result, "Poll OpenXR events");
            if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
                throw TrackingSessionLost("OpenXR instance loss pending");
            }
            if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                const auto& change = reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(event);
                if (change.session == session)
                    originChanges.emplace(change.changeTime, change.referenceSpaceType);
            }
            if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
            const auto& state = reinterpret_cast<const XrEventDataSessionStateChanged&>(event);
            if (state.session != session) continue;
            sessionState = state.state;
            if (firstVisible && state.state == XR_SESSION_STATE_VISIBLE) {
                // The first projection starts SteamVR's scene transition. Take the
                // final startup center once the compositor makes the scene visible.
                firstVisible = false;
                recenterPending = true;
            }
            log("OpenXR session state %d.\n", state.state);
            if (state.state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                begin.primaryViewConfigurationType = stereo;
                check(xrBeginSession(session, &begin), "Begin headset session");
                running = true;
            } else if (state.state == XR_SESSION_STATE_STOPPING) {
                check(xrEndSession(session), "Suspend headset session");
                running = false;
            } else if (state.state == XR_SESSION_STATE_LOSS_PENDING) {
                throw TrackingSessionLost("OpenXR session loss pending");
            } else if (state.state == XR_SESSION_STATE_EXITING) return false;
        }
    }

    bool centerIn(XrReferenceSpaceType type) {
        constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
        const XrSpace base = type == XR_REFERENCE_SPACE_TYPE_STAGE ? stage : local;
        check(xrLocateSpace(head, base, frame.predictedDisplayTime, &location), "Locate head for recentering");
        if ((location.locationFlags & valid) != valid) return false;

        const auto [x, y, z, w] = location.pose.orientation;
        const float yawX = 2 * (x*z + w*y);
        const float yawZ = 1 - 2 * (x*x + y*y);
        if (std::hypot(yawX, yawZ) < 0.01f) return false;
        const float halfYaw = 0.5f * std::atan2(yawX, yawZ);
        XrReferenceSpaceCreateInfo reference{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        reference.referenceSpaceType = type;
        reference.poseInReferenceSpace.position = location.pose.position;
        reference.poseInReferenceSpace.orientation = {0, std::sin(halfYaw), 0, std::cos(halfYaw)};
        XrSpace centered = XR_NULL_HANDLE;
        check(xrCreateReferenceSpace(session, &reference, &centered), "Create centered tracking space");
        if (space != local && space != stage) xrDestroySpace(space);
        space = centered;
        recenterSpace = type;
        recenterPending = false;
        log("Centered headset in %s.\n", type == XR_REFERENCE_SPACE_TYPE_STAGE ? "STAGE" : "LOCAL");
        return true;
    }

    void updateTrackingOrigin() {
        while (!originChanges.empty() && originChanges.begin()->first <= frame.predictedDisplayTime) {
            if (originChanges.begin()->second == recenterSpace) recenterPending = true;
            originChanges.erase(originChanges.begin());
        }
        const bool pressed = sessionState == XR_SESSION_STATE_FOCUSED && gamepad().recenterPressed();
        if (pressed && !recenterDown) recenterPending = true;
        recenterDown = pressed;

        // SteamVR can switch tracking universes after three seconds of LOCAL views.
        // Use a player-centered STAGE as soon as its pose can actually be located.
        const auto now = Clock::now();
        if (stage && recenterSpace == XR_REFERENCE_SPACE_TYPE_LOCAL && now >= nextOriginCheck) {
            nextOriginCheck = now + std::chrono::milliseconds(250);
            if (centerIn(XR_REFERENCE_SPACE_TYPE_STAGE)) return;
        }
        if (recenterPending) centerIn(recenterSpace);
    }

    bool begin(IDXGISwapChain* swapchain) {
        gameplayFramePeriod = 0;
        if (disabled || !swapchain) return false;
        if (!session && !initialize(swapchain)) return false;
        if (begun) end(false);
        if (!poll()) {
            DXGI_SWAP_CHAIN_DESC desc{};
            if (SUCCEEDED(swapchain->GetDesc(&desc)) && desc.OutputWindow)
                PostMessageW(desc.OutputWindow, WM_CLOSE, 0, 0);
            disable("The runtime requested game exit");
            return false;
        }
        if (!running) {
            gamepad().setVr({}, false);
            return false;
        }
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        check(xrWaitFrame(session, &wait, &frame), "Wait for predicted display time");
        gameplayFramePeriod = frame.predictedDisplayPeriod;
        xrGamepad.sync(session, sessionState == XR_SESSION_STATE_FOCUSED);
        XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
        check(xrBeginFrame(session, &beginInfo), "Begin OpenXR frame");
        begun = true;
        if (!frame.shouldRender) {
            end(false);
            return false;
        }
        updateTrackingOrigin();
        if (FAILED(swapchain->GetBuffer(0, IID_PPV_ARGS(&source)))) {
            throw std::runtime_error("Read the native back buffer");
        }
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        if (!eyes[0].chain || desc.Width != sourceDesc.Width || desc.Height != sourceDesc.Height ||
            desc.Format != sourceDesc.Format || desc.SampleDesc.Count != sourceDesc.SampleDesc.Count) {
            configureEyes(desc);
        }
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType = stereo;
        locate.displayTime = frame.predictedDisplayTime;
        locate.space = space;
        XrViewState state{XR_TYPE_VIEW_STATE};
        uint32_t count = 0;
        check(xrLocateViews(session, &locate, &state, uint32_t(views.size()), &count, views.data()), "Locate headset eyes");
        constexpr auto valid = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
        if (count != views.size() || (state.viewStateFlags & valid) != valid || !eyes[0].prepare() || !eyes[1].prepare()) {
            end(false);
            return false;
        }
        for (unsigned eye = 0; eye < views.size(); ++eye) frusta[eye] = frustumFor(views[eye].fov);
        // Keep the native buffer only during this pair, so the desktop swapchain can resize.
        copied = 0;
        rendering = true;
        return true;
    }

    void copy(unsigned eyeIndex) {
        if (!rendering || eyeIndex >= eyes.size()) return;
        auto& eye = eyes[eyeIndex];
        auto* submittedTexture = eye.images.at(eye.index).texture;
        context->CopyResource(submittedTexture, source.Get());
        eye.release();
        copied |= 1u << eyeIndex;
        if (eyeIndex == 0) {
            clearSceneTargets(context.Get(), source.Get());
            return;
        }
        if (copied != 3) {
            end(false);
            return;
        }
        end(true);
    }

    void end(bool submit) {
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        const auto* base = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
        XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
        endInfo.displayTime = frame.predictedDisplayTime;
        endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        if (submit) {
            for (unsigned i = 0; i < eyes.size(); ++i) {
                auto& layer = layers[i];
                layer.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                layer.pose = views[i].pose;
                layer.fov = views[i].fov;
                layer.subImage.swapchain = eyes[i].chain;
                layer.subImage.imageRect.extent = {int32_t(sourceDesc.Width), int32_t(sourceDesc.Height)};
            }
            projection.space = space;
            projection.viewCount = uint32_t(layers.size());
            projection.views = layers.data();
            endInfo.layerCount = 1;
            endInfo.layers = &base;
        }
        source.Reset();
        rendering = begun = false;
        check(xrEndFrame(session, &endInfo), "Submit OpenXR frame");
        if (submit && !submittedFirstFrame) {
            submittedFirstFrame = true;
            log("Submitted the first stereo frame.\n");
        }
    }

    void disable(const char* why) {
        log("Direct OpenXR stopped: %s.\n", why);
        disabled = true;
        if (begun) {
            try { end(false); } catch (const std::exception&) {}
        }
        destroy();
    }

    void handleFailure(const std::exception& error) {
        if (!dynamic_cast<const TrackingSessionLost*>(&error)) {
            disable(error.what());
            return;
        }
        log("Reconnecting after %s.\n", error.what());
        destroy();
        nextInit = Clock::now() + std::chrono::seconds(1);
    }

    void destroy() {
        gamepad().setVr({}, false);
        for (auto& eye : eyes) {
            if (eye.chain) xrDestroySwapchain(eye.chain);
            eye = {};
        }
        if (space && space != local && space != stage) xrDestroySpace(space);
        if (head) xrDestroySpace(head);
        if (stage) xrDestroySpace(stage);
        if (local) xrDestroySpace(local);
        if (session) xrDestroySession(session);
        if (xrGamepad.set) xrDestroyActionSet(xrGamepad.set);
        if (instance) xrDestroyInstance(instance);
        source.Reset();
        context.Reset();
        space = head = stage = local = XR_NULL_HANDLE;
        session = XR_NULL_HANDLE;
        instance = XR_NULL_HANDLE;
        system = XR_NULL_SYSTEM_ID;
        xrGamepad = {};
        running = begun = rendering = false;
        sessionState = XR_SESSION_STATE_UNKNOWN;
        gameplayFramePeriod = 0;
        recenterSpace = XR_REFERENCE_SPACE_TYPE_LOCAL;
        recenterPending = true;
        recenterDown = false;
        firstVisible = true;
        nextOriginCheck = {};
        originChanges.clear();
        submittedFirstFrame = false;
        copied = 0;
    }
};

DirectOpenXr& bridge() {
    // OpenXR shutdown runs on the game thread if the session is lost. Avoid
    // runtime calls from DLL process detach while Windows holds its loader lock.
    static auto* state = new DirectOpenXr;
    return *state;
}

bool launchVerified() {
    static const bool verified = [] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"T4K_XR_PREFLIGHT_PASSED", value, 2) == 1 && value[0] == L'1';
    }();
    return verified;
}

// The Win10 window procedure is the only caller of this native mute setter.
// Keep the desktop request for the interval when the headset scene is hidden.
bool desktopWantsMute = false;

bool sceneVisible() {
    const auto state = bridge().sessionState;
    return state == XR_SESSION_STATE_VISIBLE || state == XR_SESSION_STATE_FOCUSED;
}

void setNativeFocusMute(void* sound, bool mute) {
    using SetFocusMute = void(__thiscall*)(void*, int);
    const auto image = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    reinterpret_cast<SetFocusMute>(image + 0x83C60)(sound, mute);
}

void syncAudioVisibility(unsigned char* game, bool wasVisible) {
    if (!game || wasVisible == sceneVisible()) return;
    auto* sound = game + 0x2410;
    const bool mute = desktopWantsMute && !sceneVisible();
    if (bool(sound[0x39EC]) != mute) {
        setNativeFocusMute(sound, mute);
        log("Native focus mute %d after headset visibility changed.\n", int(mute));
    }
}

}  // namespace

extern "C" __declspec(dllexport) void __fastcall T4kWindowAudio(void* sound, void*, int mute) {
    desktopWantsMute = mute != 0;
    const bool visible = launchVerified() && sceneVisible();
    setNativeFocusMute(sound, desktopWantsMute && !visible);
    if (desktopWantsMute && visible) log("Desktop lost focus while headset audio remained active.\n");
}

extern "C" __declspec(dllexport) void __cdecl T4kShutdownXr() {
    if (launchVerified() && bridge().instance) bridge().disable("Game is shutting down");
}

extern "C" __declspec(dllexport) DWORD WINAPI T4kReadGamepad(DWORD index, XINPUT_STATE* state) {
    const auto* image = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    // Forward to the same XInput 1.4 import as the stock game.
    GamepadInput::ReadPad readPad;
    std::memcpy(&readPad, image + 0xB0284, sizeof(readPad));
    return gamepad().read(index, state, readPad, GetTickCount64());
}

extern "C" __declspec(dllexport) int __cdecl T4kCheckXr() {
    DirectOpenXr xr;
    try {
        if (!xr.findSystem()) {
            xr.destroy();
            return 2;
        }
        const auto requirements = graphicsRequirements(xr.instance, xr.system);
        ComPtr<IDXGIFactory1> factory;
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<ID3D11Device> device;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) throw std::runtime_error("Create preflight DXGI factory");
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.AdapterLuid.HighPart == requirements.adapterLuid.HighPart &&
                desc.AdapterLuid.LowPart == requirements.adapterLuid.LowPart) break;
            adapter.Reset();
        }
        if (!adapter || FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, &requirements.minFeatureLevel, 1, D3D11_SDK_VERSION,
            &device, nullptr, nullptr))) throw std::runtime_error("Create preflight D3D11 device");
        xr.createSession(device.Get());
        xr.destroy();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "OpenXR preflight: %s.\n", error.what());
        xr.destroy();
        return 1;
    }
}

extern "C" __declspec(dllexport) void __cdecl T4kChooseXrSize(UINT* rendererSize, UINT* bufferSize) {
    if (!launchVerified()) return;
    try {
        bridge().chooseSize(rendererSize, bufferSize);
    } catch (const std::exception& error) {
        bridge().handleFailure(error);
    }
}

extern "C" __declspec(dllexport) void __cdecl T4kSetGameplayStep(float* nativeScale) {
    if (!launchVerified()) return;
    auto& xr = bridge();
    if (xr.disabled || !xr.running || xr.gameplayFramePeriod <= 0) return;
    // Native movement coefficients use 60 updates per second as their reference.
    // This update precedes the next xrWaitFrame, so use the latest runtime period.
    const float scale = static_cast<float>(60.0 * xr.gameplayFramePeriod / 1e9);
    *nativeScale = scale;
}

extern "C" __declspec(dllexport) void __cdecl T4kConfigureStartup(unsigned char* stereoFlag) {
    *stereoFlag = launchVerified() ? 1 : 0;
    if (*stereoFlag) log("Initialized native stereo renderer without the desktop postprocess.\n");
}

namespace {

struct StartupDialog {
    DLGPROC nativeProc;
    LPARAM nativeParameter;
};

INT_PTR CALLBACK acceptStartupDialog(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    constexpr auto stateKey = L"T4kOpenXrStartupDialog";
    if (message == WM_INITDIALOG) {
        auto* dialog = reinterpret_cast<StartupDialog*>(lparam);
        SetPropW(window, stateKey, dialog);
        dialog->nativeProc(window, message, wparam, dialog->nativeParameter);
        const auto button = GetDlgItem(window, IDOK);
        return dialog->nativeProc(window, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), reinterpret_cast<LPARAM>(button));
    }
    auto* dialog = static_cast<StartupDialog*>(GetPropW(window, stateKey));
    if (!dialog) return FALSE;
    if (message == WM_NCDESTROY) RemovePropW(window, stateKey);
    return dialog->nativeProc(window, message, wparam, lparam);
}

}  // namespace

extern "C" __declspec(dllexport) INT_PTR WINAPI T4kStartWithoutDialog(HINSTANCE instance, LPCWSTR resource,
        HWND parent, DLGPROC nativeProc, LPARAM parameter) {
    if (!launchVerified()) return DialogBoxParamW(instance, resource, parent, nativeProc, parameter);
    StartupDialog dialog{nativeProc, parameter};
    const auto result = DialogBoxParamW(instance, resource, parent, acceptStartupDialog, reinterpret_cast<LPARAM>(&dialog));
    log("Accepted the native startup dialog before showing it.\n");
    return result;
}

extern "C" __declspec(dllexport) HRESULT WINAPI T4kSkipIntro(LPCWSTR, BOOL, DWORD, void*, HWND, void** player) {
    if (player) *player = nullptr;
    log("Skipped the Atari startup video.\n");
    return E_ABORT;
}

extern "C" __declspec(dllexport) void __cdecl T4kBeginXr(IDXGISwapChain* swapchain, unsigned char* stereoFlag,
                                                        unsigned char* rendererModes, unsigned char* game) {
    *stereoFlag = 0;
    if (!launchVerified()) return;
    const bool wasVisible = sceneVisible();
    try {
        *stereoFlag = bridge().begin(swapchain) ? 1 : 0;
    } catch (const std::exception& error) {
        bridge().handleFailure(error);
    }
    syncAudioVisibility(game, wasVisible);
    // Match the native renderer's stereo/desktop initialization. Its projected
    // vector and text paths consult these fields independently of the eye loop.
    rendererModes[0] = *stereoFlag;
    rendererModes[2] = *stereoFlag;
}

extern "C" __declspec(dllexport) void __cdecl T4kCopyXr(IDXGISwapChain*, unsigned eye) {
    try {
        bridge().copy(eye);
    } catch (const std::exception& error) {
        bridge().handleFailure(error);
    }
}

extern "C" __declspec(dllexport) const float* __cdecl T4kXrOverlay(const float* nativeMatrix) {
    auto& xr = bridge();
    if (!xr.rendering || !nativeMatrix) return nativeMatrix;
    const unsigned eye = (xr.copied & 1) ? 1 : 0;
    const auto& frustum = xr.frusta[eye];
    const float scaleX = frustum.scaleX / ((xr.frusta[0].scaleX + xr.frusta[1].scaleX) * 0.5f);
    const float scaleY = frustum.scaleY / ((xr.frusta[0].scaleY + xr.frusta[1].scaleY) * 0.5f);
    std::memcpy(xr.overlayMatrix.data(), nativeMatrix, sizeof(xr.overlayMatrix));
    // The native overlay is already in clip space. In a perspective eye image,
    // the forward ray is at (-centerX, -centerY), since w = -z.
    for (unsigned column = 0; column < 4; ++column) {
        xr.overlayMatrix[column] = scaleX * nativeMatrix[column] - frustum.centerX * nativeMatrix[12 + column];
        xr.overlayMatrix[4 + column] = scaleY * nativeMatrix[4 + column] - frustum.centerY * nativeMatrix[12 + column];
    }
    return xr.overlayMatrix.data();
}

extern "C" __declspec(dllexport) void __cdecl T4kXrCamera(float* view, float* projection, unsigned eye) {
    const auto& xr = bridge();
    if (!xr.rendering || eye >= xr.views.size() || !view || !projection) return;
    hudCamera.prepare(view, xr.views[eye].pose, eye);
    applyPose(view, xr.views[eye].pose);
    applyFrustum(projection, xr.frusta[eye]);
}

extern "C" __declspec(dllexport) void __cdecl T4kBeginHudCamera(unsigned char* renderer, unsigned eye) {
    if (bridge().rendering) hudCamera.begin(renderer, eye);
}

extern "C" __declspec(dllexport) void __cdecl T4kUseStereoTextProjection(unsigned char* renderer) {
    if (bridge().rendering) *reinterpret_cast<float*>(renderer + 0x2C28) = 1.0f;
}

extern "C" __declspec(dllexport) void __cdecl T4kEndHudCamera() {
    hudCamera.end();
}

extern "C" __declspec(dllexport) HRESULT WINAPI T4kGraphicsFactory(REFIID iid, void** output) {
    ComPtr<IDXGIFactory1> factory;
    const auto result = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    return SUCCEEDED(result) ? factory->QueryInterface(iid, output) : result;
}
