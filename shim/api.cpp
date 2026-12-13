// MIT License
//
// Copyright(c) 2024-2026 Matthieu Bucchianeri
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this softwareand associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#include "pch.h"

#include "log.h"
#include "driver.h"
#include "utils.h"

using namespace ovrnull::driver;
using namespace ovrnull::log;
using namespace ovrnull::utils;

namespace {

    ovrResult g_lastError = ovrError_NotInitialized;

    ovrResult OvrResultWrapper(ovrResult result) {
        g_lastError = result;
        return result;
    }

} // namespace

// The SDK minor version the game was built for (0 = unknown). SDK 1.17 changed several structs (OVR_MIN_REQUESTABLE_MINOR_VERSION is 17 in the current
// header); the real runtime answers an older client in its own layout. A game of 2017 (Lone Echo 1) is such a client.
static unsigned int g_requestedMinor = 0;
static bool OldAbi() {
    return g_requestedMinor != 0 && g_requestedMinor < 17;
}

OVR_PUBLIC_FUNCTION(ovrResult) ovr_Initialize(const ovrInitParams* inputParams) {
    g_requestedMinor = 0;
    if (inputParams && (inputParams->Flags & ovrInit_RequestVersion)) {
        g_requestedMinor = inputParams->RequestedMinorVersion;
    }
    char b[96];
    sprintf_s(b, sizeof(b), "ovr_Initialize: requested minor version %u%s", g_requestedMinor, OldAbi() ? " (older than 1.17: old struct layouts)" : "");
    ovrnull::driver::BridgeLog(b);
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(void) ovr_Shutdown() {
    // TODO: Delete all Driver instances.
}

OVR_PUBLIC_FUNCTION(void) ovr_GetLastErrorInfo(ovrErrorInfo* errorInfo) {
    if (errorInfo) {
        errorInfo->Result = g_lastError;
        sprintf_s(errorInfo->ErrorString, sizeof(errorInfo->ErrorString), "ovrResult_%d", (int)errorInfo->Result);
    }
}

OVR_PUBLIC_FUNCTION(const char*) ovr_GetVersionString() {
    return "OVRNull";
}

OVR_PUBLIC_FUNCTION(int) ovr_TraceMessage(int level, const char* message) {
    TraceLoggingWrite(g_traceProvider, "Log", TLArg(message, "Message"), TLArg("OVR", "Origin"));
    return (int)strlen(message);
}

OVR_PUBLIC_FUNCTION(ovrResult) ovr_Create(ovrSession* pSession, ovrGraphicsLuid* pLuid) {
    IDriver* const interop = CreateDriver();

    const LUID adapterLuid = interop->GetAdapterLuid();
    memcpy(pLuid, &adapterLuid, sizeof(LUID));
    *pSession = (ovrSession)interop;

    return OvrResultWrapper(ovrSuccess);
}

#define DECLARE_INTEROP(interop) IDriver* const interop = (IDriver*)session;

OVR_PUBLIC_FUNCTION(void) ovr_Destroy(ovrSession session) {
    DECLARE_INTEROP(interop);
    delete interop;
}

OVR_PUBLIC_FUNCTION(double) ovr_GetTimeInSeconds() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return QpcToOvrTime(now);
}

OVR_PUBLIC_FUNCTION(ovrHmdDesc) ovr_GetHmdDesc(ovrSession session) {
    DECLARE_INTEROP(interop);
    ovrHmdDesc hmdDesc{};
    hmdDesc.Type = ovrHmd_None;
    if (interop) {
        hmdDesc.Type = ovrHmd_Other;
        sprintf_s(hmdDesc.ProductName, sizeof(hmdDesc.ProductName), "%s", interop->GetModelNumber().c_str());
        sprintf_s(hmdDesc.Manufacturer, sizeof(hmdDesc.Manufacturer), "%s", interop->GetManufacturerName().c_str());
        sprintf_s(hmdDesc.SerialNumber, sizeof(hmdDesc.SerialNumber), "0000");
        hmdDesc.Resolution = interop->GetRecommendedResolution();
        hmdDesc.DefaultTrackingCaps = hmdDesc.AvailableTrackingCaps =
            ovrTrackingCap_Orientation | ovrTrackingCap_Position;
        hmdDesc.DefaultEyeFov[ovrEye_Left] = hmdDesc.MaxEyeFov[ovrEye_Left] = interop->GetEyeFov(ovrEye_Left);
        hmdDesc.DefaultEyeFov[ovrEye_Right] = hmdDesc.MaxEyeFov[ovrEye_Right] = interop->GetEyeFov(ovrEye_Right);
        hmdDesc.DisplayRefreshRate = interop->GetDisplayRate();
    }
    return hmdDesc;
}

static ovrEyeRenderDesc GetRenderDescCurrent(ovrSession session, ovrEyeType eyeType, ovrFovPort fov) {
    DECLARE_INTEROP(interop);
    ovrEyeRenderDesc renderDesc{};
    renderDesc.Eye = eyeType;
    renderDesc.Fov = interop->GetEyeFov(eyeType);
    renderDesc.DistortedViewport.Size = interop->GetRecommendedResolution();
    renderDesc.PixelsPerTanAngleAtCenter.x =
        renderDesc.DistortedViewport.Size.w / (renderDesc.Fov.LeftTan + renderDesc.Fov.RightTan);
    renderDesc.PixelsPerTanAngleAtCenter.y =
        renderDesc.DistortedViewport.Size.h / (renderDesc.Fov.UpTan + renderDesc.Fov.DownTan);
    renderDesc.HmdToEyePose = interop->GetEyePose(eyeType);
    return renderDesc;
}

// ovrEyeRenderDesc before SDK 1.17: the eye's offset from the head centre is an ovrVector3f (HmdToEyeViewOffset), not an ovrPosef: 56 bytes, not 72.
struct ovrEyeRenderDescPre117 {
    ovrEyeType Eye;
    ovrFovPort Fov;
    ovrRecti DistortedViewport;
    ovrVector2f PixelsPerTanAngleAtCenter;
    ovrVector3f HmdToEyeViewOffset;
};
static_assert(sizeof(ovrEyeRenderDescPre117) == 56, "pre-1.17 ovrEyeRenderDesc");

// The export. A struct return goes through a hidden pointer (x64: the buffer in RCX, handed back in RAX), so the size the caller gave us is the
// caller's SDK's: write 56 bytes for a pre-1.17 game, 72 for the current layout. Declared here without the header's prototype and exported
// under the real name (an old game's 56-byte buffer must not be overrun by the 72-byte struct).
extern "C" void* ovr_GetRenderDescAbi(void* ret, ovrSession session, ovrEyeType eyeType, const ovrFovPort* fov) {
    const ovrEyeRenderDesc d = GetRenderDescCurrent(session, eyeType, *fov);
    if (OldAbi()) {
        ovrEyeRenderDescPre117 o{};
        o.Eye = d.Eye;
        o.Fov = d.Fov;
        o.DistortedViewport = d.DistortedViewport;
        o.PixelsPerTanAngleAtCenter = d.PixelsPerTanAngleAtCenter;
        o.HmdToEyeViewOffset = d.HmdToEyePose.Position;
        memcpy(ret, &o, sizeof(o));
    } else {
        memcpy(ret, &d, sizeof(d));
    }
    return ret;
}
#pragma comment(linker, "/EXPORT:ovr_GetRenderDesc=ovr_GetRenderDescAbi")
// OVRNull's stubs.cpp (ovr_GetRenderDesc2) calls ovr_GetRenderDesc by name: resolve that reference to the same function (the call convention is the same)
#pragma comment(linker, "/ALTERNATENAME:ovr_GetRenderDesc=ovr_GetRenderDescAbi")

OVR_PUBLIC_FUNCTION(ovrSizei)
ovr_GetFovTextureSize(ovrSession session, ovrEyeType eye, ovrFovPort fov, float pixelsPerDisplayPixel) {
    DECLARE_INTEROP(interop);
    const ovrSizei recommendedResolution = interop->GetRecommendedResolution();
    const ovrFovPort fullFov = interop->GetEyeFov(eye);
    ovrSizei size{};
    size.w = int(recommendedResolution.w * (fullFov.RightTan + fullFov.LeftTan) / (fov.RightTan + fov.LeftTan) *
                 pixelsPerDisplayPixel);
    size.w = ((size.w + 1) / 2) * 2;

    size.h = int(recommendedResolution.h * (fullFov.DownTan + fullFov.UpTan) / (fov.DownTan + fov.UpTan) *
                 pixelsPerDisplayPixel);
    size.h = ((size.h + 1) / 2) * 2;
    return size;
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetFovStencil(ovrSession session, const ovrFovStencilDesc* fovStencilDesc, ovrFovStencilMeshBuffer* meshBuffer) {
    DECLARE_INTEROP(interop);
    meshBuffer->UsedVertexCount = meshBuffer->UsedIndexCount = 0;
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetSessionStatus(ovrSession session, ovrSessionStatus* sessionStatus) {
    DECLARE_INTEROP(interop);
    sessionStatus->IsVisible = true;
    sessionStatus->HmdPresent = true;
    sessionStatus->HmdMounted = true;
    sessionStatus->DisplayLost = false;
    sessionStatus->ShouldQuit = false;
    sessionStatus->ShouldRecenter = false;
    sessionStatus->HasInputFocus = true;
    sessionStatus->OverlayPresent = false;
    sessionStatus->DepthRequested = true;
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_SetTrackingOriginType(ovrSession session, ovrTrackingOrigin origin) {
    DECLARE_INTEROP(interop);
    interop->SetStageTracking(origin != ovrTrackingOrigin_EyeLevel);
    return ovrSuccess;
}

OVR_PUBLIC_FUNCTION(ovrTrackingOrigin) ovr_GetTrackingOriginType(ovrSession session) {
    DECLARE_INTEROP(interop);
    return interop->IsStageTracking() ? ovrTrackingOrigin_FloorLevel : ovrTrackingOrigin_EyeLevel;
}

OVR_PUBLIC_FUNCTION(ovrTrackingState)
ovr_GetTrackingState(ovrSession session, double absTime, ovrBool latencyMarker) {
    DECLARE_INTEROP(interop);
    ovrTrackingState trackingState{};
    ovrTrackedDeviceType type = ovrTrackedDevice_HMD;
    if (OVR_UNQUALIFIED_SUCCESS(ovr_GetDevicePoses(session, &type, 1, absTime, &trackingState.HeadPose))) {
        trackingState.StatusFlags = ovrStatus_OrientationValid | ovrStatus_OrientationTracked |
                                    ovrStatus_PositionValid | ovrStatus_PositionTracked;
    }
    type = ovrTrackedDevice_LTouch;
    if (OVR_UNQUALIFIED_SUCCESS(
            ovr_GetDevicePoses(session, &type, 1, absTime, &trackingState.HandPoses[ovrHand_Left]))) {
        trackingState.HandStatusFlags[ovrHand_Left] = ovrStatus_OrientationValid | ovrStatus_OrientationTracked |
                                                      ovrStatus_PositionValid | ovrStatus_PositionTracked;
    }
    type = ovrTrackedDevice_RTouch;
    if (OVR_UNQUALIFIED_SUCCESS(
            ovr_GetDevicePoses(session, &type, 1, absTime, &trackingState.HandPoses[ovrHand_Right]))) {
        trackingState.HandStatusFlags[ovrHand_Right] = ovrStatus_OrientationValid | ovrStatus_OrientationTracked |
                                                       ovrStatus_PositionValid | ovrStatus_PositionTracked;
    }
    trackingState.CalibratedOrigin = OVR::Posef::Identity();
    return trackingState;
}

// Rift-era games ask for the external tracking sensors and some refuse to run with none ("hardware error: sensors"). A headset streamed by AirFrameXR tracks
// itself, so the bridge reports two virtual CV1-like sensors, connected and tracked, a metre and a half in front of the player facing them. Nothing
// reads their pose for tracking; they only have to exist. (These replace OVRNull's stubs: build.ps1 drops those.)
static constexpr unsigned int kVirtualTrackers = 2;

OVR_PUBLIC_FUNCTION(unsigned int) ovr_GetTrackerCount(ovrSession session) {
    return kVirtualTrackers;
}

OVR_PUBLIC_FUNCTION(ovrTrackerDesc) ovr_GetTrackerDesc(ovrSession session, unsigned int trackerDescIndex) {
    ovrTrackerDesc desc{};
    if (trackerDescIndex < kVirtualTrackers) {
        desc.FrustumHFovInRadians = 1.7453f; // CV1 sensor: about 100 x 70 degrees, 0.4 to 2.5 m
        desc.FrustumVFovInRadians = 1.2217f;
        desc.FrustumNearZInMeters = 0.4f;
        desc.FrustumFarZInMeters = 2.5f;
    }
    return desc;
}

OVR_PUBLIC_FUNCTION(ovrTrackerPose) ovr_GetTrackerPose(ovrSession session, unsigned int trackerPoseIndex) {
    ovrTrackerPose pose{};
    if (trackerPoseIndex < kVirtualTrackers) {
        pose.TrackerFlags = ovrTracker_Connected | ovrTracker_PoseTracked;
        // in front (-Z) of the origin, left and right, 1 m up, turned 180 degrees about Y so the sensor's -Z axis looks at the player
        pose.Pose.Position = {trackerPoseIndex == 0 ? -0.6f : 0.6f, 1.0f, -1.5f};
        pose.Pose.Orientation = {0.f, 1.f, 0.f, 0.f};
        pose.LeveledPose = pose.Pose;
    }
    return pose;
}

// Not in the public headers: some games (Arktika.1) make their libovr loader require this export and refuse to start without it
// (ovrError_LibLoad). The extra trailing argument (a sensor-data output in the Oculus runtime) is ignored here.
OVR_PUBLIC_FUNCTION(ovrTrackingState)
ovr_GetTrackingStateWithSensorData(ovrSession session, double absTime, ovrBool latencyMarker, void* sensorData) {
    return ovr_GetTrackingState(session, absTime, latencyMarker);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetDevicePoses(ovrSession session,
                   ovrTrackedDeviceType* deviceTypes,
                   int deviceCount,
                   double absTime,
                   ovrPoseStatef* outDevicePoses) {
    DECLARE_INTEROP(interop);
    for (int i = 0; i < deviceCount; i++) {
        switch (deviceTypes[i]) {
        case ovrTrackedDevice_HMD:
            *outDevicePoses = interop->GetHmdPose(absTime);
            break;
        case ovrTrackedDevice_LTouch:
            *outDevicePoses = interop->GetControllerPose(ovrHand_Left, absTime);
            break;
        case ovrTrackedDevice_RTouch:
            *outDevicePoses = interop->GetControllerPose(ovrHand_Right, absTime);
            break;
        default:
            return OvrResultWrapper(ovrError_DeviceUnavailable);
        }
    }
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetInputState(ovrSession session, ovrControllerType controllerType, ovrInputState* inputState) {
    DECLARE_INTEROP(interop);
    *inputState = {};
    if (controllerType & ovrControllerType_Touch) {
        *inputState = interop->GetControllerButtons();
    }
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(unsigned int) ovr_GetConnectedControllerTypes(ovrSession session) {
    DECLARE_INTEROP(interop);
    unsigned int types = 0;
    if (interop->HasController(ovrHand_Left)) {
        types |= ovrControllerType_LTouch;
    }
    if (interop->HasController(ovrHand_Right)) {
        types |= ovrControllerType_RTouch;
    }
    return types;
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_SetControllerVibration(ovrSession session, ovrControllerType controllerType, float frequency, float amplitude) {
    DECLARE_INTEROP(interop);
    if (controllerType & ovrControllerType_Touch) {
        interop->SetControllerVibration(
            (controllerType == ovrControllerType_LTouch) ? ovrHand_Left : ovrHand_Right, frequency, amplitude);
    }
    return OvrResultWrapper(ovrSuccess);
}

// AirFrameXR: native libovr games (Lone Echo II) stream haptics as buffers of 8-bit amplitude samples (320 Hz, a few per frame) instead of calling
// ovr_SetControllerVibration. The strongest sample of each buffer is the hand's current amplitude; the host already turns the shim's per-hand
// (frequency, amplitude) into ALVR haptic pulses, a silent buffer stops them. The stub in OVRNull's stubs.cpp is removed by tools/remote/stage11.
OVR_PUBLIC_FUNCTION(ovrResult)
ovr_SubmitControllerVibration(ovrSession session, ovrControllerType controllerType, const ovrHapticsBuffer* buffer) {
    if (!buffer || (buffer->SamplesCount > 0 && !buffer->Samples)) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    if (controllerType != ovrControllerType_LTouch && controllerType != ovrControllerType_RTouch) {
        return OvrResultWrapper(ovrSuccess);
    }
    DECLARE_INTEROP(interop);
    unsigned peak = 0;
    const uint8_t* samples = (const uint8_t*)buffer->Samples;
    for (int i = 0; i < buffer->SamplesCount; i++) {
        if (samples[i] > peak) peak = samples[i];
    }
    interop->SetControllerVibration(controllerType == ovrControllerType_LTouch ? ovrHand_Left : ovrHand_Right, 0.f, (float)peak / 255.f);
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_CreateTextureSwapChainDX(ovrSession session,
                             IUnknown* d3dPtr,
                             const ovrTextureSwapChainDesc* desc,
                             ovrTextureSwapChain* out_TextureSwapChain) {
    ComPtr<ID3D11Device> device;
    if (SUCCEEDED(d3dPtr->QueryInterface(device.ReleaseAndGetAddressOf()))) {
        DECLARE_INTEROP(interop);
        interop->SetSubmissionDevice(device.Get());
        *out_TextureSwapChain = (ovrTextureSwapChain)interop->CreateSwapchain(*desc);
        return OvrResultWrapper(ovrSuccess);
    }
    // AirFrameXR: DX12 (the app passes its ID3D12CommandQueue).
    {
        DECLARE_INTEROP(interop);
        if (interop->SetSubmissionQueue12(d3dPtr)) {
            void* chain = interop->CreateSwapchain(*desc);
            if (chain) {
                *out_TextureSwapChain = (ovrTextureSwapChain)chain;
                return OvrResultWrapper(ovrSuccess);
            }
            return OvrResultWrapper(ovrError_RuntimeException);
        }
    }
    TraceLoggingWrite(g_traceProvider, "OVR_CreateTextureSwapChainDX_Unsupported");
    return OvrResultWrapper(ovrError_Unsupported);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetTextureSwapChainLength(ovrSession session, ovrTextureSwapChain chain, int* out_Length) {
    DECLARE_INTEROP(interop);
    ovrTextureSwapChainDesc desc = interop->GetSwapchainDesc(chain);
    if (desc.Format == OVR_FORMAT_UNKNOWN) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    *out_Length = desc.StaticImage ? 1 : 3;
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetTextureSwapChainDesc(ovrSession session, ovrTextureSwapChain chain, ovrTextureSwapChainDesc* out_Desc) {
    DECLARE_INTEROP(interop);
    ovrTextureSwapChainDesc desc = interop->GetSwapchainDesc(chain);
    if (desc.Format == OVR_FORMAT_UNKNOWN) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    *out_Desc = desc;
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetTextureSwapChainBufferDX(ovrSession session, ovrTextureSwapChain chain, int index, IID iid, void** out_Buffer) {
    DECLARE_INTEROP(interop);
    if (interop->IsD3D12()) {
        ID3D12Resource* resource = interop->GetSwapchainImage12(chain, index);
        if (!resource) {
            return OvrResultWrapper(ovrError_InvalidParameter);
        }
        return OvrResultWrapper(SUCCEEDED(resource->QueryInterface(iid, out_Buffer)) ? ovrSuccess : ovrError_InvalidParameter);
    }
    ID3D11Texture2D* texture = interop->GetSwapchainImage(chain, index);
    if (!texture) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    texture->AddRef();
    *out_Buffer = texture;
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetTextureSwapChainCurrentIndex(ovrSession session, ovrTextureSwapChain chain, int* out_Index) {
    DECLARE_INTEROP(interop);
    int index = interop->GetSwapchainImageIndex(chain);
    if (index < 0) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    *out_Index = index;
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult) ovr_CommitTextureSwapChain(ovrSession session, ovrTextureSwapChain chain) {
    DECLARE_INTEROP(interop);
    if (!interop->CommitSwapchainImage(chain)) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(void) ovr_DestroyTextureSwapChain(ovrSession session, ovrTextureSwapChain chain) {
    if (chain) {
        DECLARE_INTEROP(interop);
        interop->DestroySwapchain(chain);
    }
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_CreateMirrorTextureWithOptionsDX(ovrSession session,
                                     IUnknown* d3dPtr,
                                     const ovrMirrorTextureDesc* desc,
                                     ovrMirrorTexture* out_MirrorTexture) {
    ComPtr<ID3D11Device> device;
    if (SUCCEEDED(d3dPtr->QueryInterface(device.ReleaseAndGetAddressOf()))) {
        DECLARE_INTEROP(interop);
        interop->SetSubmissionDevice(device.Get());
        ovrTextureSwapChainDesc interopDesc{};
        interopDesc.Width = desc->Width;
        interopDesc.Height = desc->Height;
        interopDesc.Format = desc->Format;
        interopDesc.BindFlags = ovrTextureBind_DX_RenderTarget;
        interopDesc.MiscFlags = desc->MiscFlags;
        interopDesc.ArraySize = interopDesc.MipLevels = interopDesc.SampleCount = 1;
        interopDesc.StaticImage = true;
        *out_MirrorTexture = (ovrMirrorTexture)interop->CreateSwapchain(interopDesc);
        interop->SetMirrorTexture(*out_MirrorTexture);
        return OvrResultWrapper(ovrSuccess);
    }
    // AirFrameXR: DX12 mirror texture, same path as the swapchains (the compositor draws into it; the app's reads of it are not synchronized).
    {
        DECLARE_INTEROP(interop);
        if (interop->SetSubmissionQueue12(d3dPtr)) {
            ovrTextureSwapChainDesc interopDesc{};
            interopDesc.Width = desc->Width;
            interopDesc.Height = desc->Height;
            interopDesc.Format = desc->Format;
            interopDesc.BindFlags = ovrTextureBind_DX_RenderTarget;
            interopDesc.MiscFlags = desc->MiscFlags;
            interopDesc.ArraySize = interopDesc.MipLevels = interopDesc.SampleCount = 1;
            interopDesc.StaticImage = true;
            void* chain = interop->CreateSwapchain(interopDesc);
            if (chain) {
                *out_MirrorTexture = (ovrMirrorTexture)chain;
                interop->SetMirrorTexture(chain);
                return OvrResultWrapper(ovrSuccess);
            }
            return OvrResultWrapper(ovrError_RuntimeException);
        }
    }
    TraceLoggingWrite(g_traceProvider, "OVR_CreateTextureSwapChainDX_Unsupported");
    return OvrResultWrapper(ovrError_Unsupported);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_GetMirrorTextureBufferDX(ovrSession session, ovrMirrorTexture mirrorTexture, IID iid, void** out_Buffer) {
    DECLARE_INTEROP(interop);
    if (interop->IsD3D12()) {
        ID3D12Resource* resource = interop->GetSwapchainImage12(mirrorTexture, 0);
        if (!resource) {
            return OvrResultWrapper(ovrError_InvalidParameter);
        }
        return OvrResultWrapper(SUCCEEDED(resource->QueryInterface(iid, out_Buffer)) ? ovrSuccess : ovrError_InvalidParameter);
    }
    ID3D11Texture2D* texture = interop->GetSwapchainImage(mirrorTexture, 0);
    if (!texture) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    texture->AddRef();
    *out_Buffer = texture;
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(void) ovr_DestroyMirrorTexture(ovrSession session, ovrMirrorTexture mirrorTexture) {
    if (mirrorTexture) {
        DECLARE_INTEROP(interop);
        interop->SetMirrorTexture(nullptr);
        interop->DestroySwapchain(mirrorTexture);
    }
}

OVR_PUBLIC_FUNCTION(ovrResult) ovr_WaitToBeginFrame(ovrSession session, long long frameIndex) {
    DECLARE_INTEROP(interop);
    interop->WaitForVsync(frameIndex);
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult) ovr_BeginFrame(ovrSession session, long long frameIndex) {
    DECLARE_INTEROP(interop);
    // No-op.
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_EndFrame(ovrSession session,
             long long frameIndex,
             const ovrViewScaleDesc* viewScaleDesc,
             ovrLayerHeader const* const* layerPtrList,
             unsigned int layerCount) {
    DECLARE_INTEROP(interop);
    std::vector<const ovrLayerHeader*> layers(layerPtrList, layerPtrList + layerCount);
    if (!interop->SubmitFrame(layers)) {
        return OvrResultWrapper(ovrError_InvalidParameter);
    }
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrResult)
ovr_SubmitFrame(ovrSession session,
                long long frameIndex,
                const ovrViewScaleDesc* viewScaleDesc,
                ovrLayerHeader const* const* layerPtrList,
                unsigned int layerCount) {
    // This is a legacy API, handle it as best as we could without too much extra work.
    ovrResult result = ovr_BeginFrame(session, frameIndex);
    if (OVR_UNQUALIFIED_SUCCESS(result)) {
        result = ovr_EndFrame(session, frameIndex, viewScaleDesc, layerPtrList, layerCount);
    }
    if (OVR_UNQUALIFIED_SUCCESS(result)) {
        result = ovr_WaitToBeginFrame(session, frameIndex);
    }
    return result;
}

OVR_PUBLIC_FUNCTION(double) ovr_GetPredictedDisplayTime(ovrSession session, long long frameIndex) {
    DECLARE_INTEROP(interop);
    return interop->GetPredictedDisplayTime(frameIndex);
}

OVR_PUBLIC_FUNCTION(ovrResult) ovr_GetPerfStats(ovrSession session, ovrPerfStats* outStats) {
    DECLARE_INTEROP(interop);
    *outStats = {};
    // VDXR only uses this information.
    outStats->FrameStatsCount = 1;
    outStats->FrameStats[0].AswIsActive = interop->IsAswActive();
    return OvrResultWrapper(ovrSuccess);
}

OVR_PUBLIC_FUNCTION(ovrBool) ovr_GetBool(ovrSession session, const char* propertyName, ovrBool defaultVal) {
    DECLARE_INTEROP(interop);

    // VDXR only uses these properties.
    const std::string_view prop = propertyName;
    if (prop == "SupportsEyeTracking") {
        return false;
    } else if (prop == "SupportsHandTracking") {
        return false;
    } else if (prop == "SupportsFaceTracking") {
        return false;
    } else if (prop == "SupportsBodyTracking") {
        return false;
    } else if (prop == "SupportsFullBodyTracking") {
        return false;
    } else if (prop == "EmulateTrackers") {
        return false;
    } else if (prop == "EmulateIndexControllers") {
        return false;
    }

    TraceLoggingWrite(g_traceProvider, "OVR_GetBool_Unsupported", TLArg(propertyName, "Property"));
    return defaultVal;
}

OVR_PUBLIC_FUNCTION(ovrBool) ovr_SetBool(ovrSession session, const char* propertyName, ovrBool value) {
    DECLARE_INTEROP(interop);

    // VDXR only uses these properties.
    const std::string_view prop = propertyName;
    if (prop == "IsVDXR") {
        return ovrTrue;
    } else if (prop == "IsOpenComposite") {
        return ovrTrue;
    }

    TraceLoggingWrite(g_traceProvider, "OVR_SetBool_Unsupported", TLArg(propertyName, "Property"));
    return ovrFalse;
}

OVR_PUBLIC_FUNCTION(float) ovr_GetFloat(ovrSession session, const char* propertyName, float defaultVal) {
    DECLARE_INTEROP(interop);

    // VDXR only uses these properties.
    const std::string_view property(propertyName);
    if (property == OVR_KEY_EYE_HEIGHT) {
        return interop->GetEyeHeight();
    }

    TraceLoggingWrite(g_traceProvider, "OVR_GetFloat_Unsupported", TLArg(propertyName, "Property"));
    return defaultVal;
}
