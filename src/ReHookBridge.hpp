// SPDX-License-Identifier: MIT
// Pure-ReHost IL2CPP hook redirection & CameraAuthority/RenderCoordination bridge
// for gkms-localify-dmm-RE plugins (e.g. Gkms.Camera.dll) inside GakuLoader.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

#include "GakuCamera.h"
#include "GakuCameraAuthority.h"
#include "GakuPlugin.h"
#include "GakuRenderCoordination.h"

namespace GakuLocalifyReHost {

enum class CameraHookRole : uint8_t {
    None = 0,
    PushState,
    EndCamera,
    VldofIsActive,
    TransformWorldPos,
    TransformLocalPos,
    TransformWorldRot,
    TransformWorldPose,
    CameraGetMain,
    ComponentGetTransform,
    CameraGetFov,
    CameraSetFov,
    Count
};

struct Il2CppMethodInfo {
    void* methodPointer;
};

class ReHookBridge {
public:
    using LogFn = void (*)(GakuLogLevel, const char*);

    void Configure(
        const GakuHostApi* host,
        const GakuRuntimeService* runtime,
        const GakuHookService* hooks,
        const GakuMainThreadService* mainThread,
        LogFn logFn) {
        host_ = host;
        runtime_ = runtime;
        hooks_ = hooks;
        mainThread_ = mainThread;
        logFn_ = logFn;

        if (host_ && host_->queryService) {
            GakuActorEntryService ae{};
            if (host_->queryService(host_->hostContext, GAKU_SERVICE_ACTOR_ENTRY,
                    GAKU_SERVICE_VERSION, sizeof(ae), &ae) == GAKU_OK &&
                ae.registerEntry && ae.unregisterEntry) {
                actorEntry_ = ae;
                hasActorEntry_ = true;
            }
        }
    }

    bool HasActorEntry() const noexcept { return hasActorEntry_; }
    bool IsCameraCoordActive() const noexcept { return cameraCoordMode_.load(std::memory_order_acquire); }

    void EnsureIl2CppResolved() {
        if (il2cppResolved_.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lock(resolveMutex_);
        if (il2cppResolved_.load(std::memory_order_acquire)) return;

        HMODULE ga = (runtime_ && runtime_->getGameAssembly)
            ? static_cast<HMODULE>(runtime_->getGameAssembly())
            : GetModuleHandleW(L"GameAssembly.dll");
        if (!ga) return;

        il2cpp_.domainGet = reinterpret_cast<DomainGetFn>(GetProcAddress(ga, "il2cpp_domain_get"));
        il2cpp_.assemblyOpen = reinterpret_cast<AssemblyOpenFn>(GetProcAddress(ga, "il2cpp_domain_assembly_open"));
        il2cpp_.assemblyImage = reinterpret_cast<AssemblyImageFn>(GetProcAddress(ga, "il2cpp_assembly_get_image"));
        il2cpp_.classFromName = reinterpret_cast<ClassFromNameFn>(GetProcAddress(ga, "il2cpp_class_from_name"));
        il2cpp_.classGetMethods = reinterpret_cast<ClassGetMethodsFn>(GetProcAddress(ga, "il2cpp_class_get_methods"));
        il2cpp_.methodGetName = reinterpret_cast<MethodGetNameFn>(GetProcAddress(ga, "il2cpp_method_get_name"));
        il2cpp_.methodGetParamCount = reinterpret_cast<MethodGetParamCountFn>(GetProcAddress(ga, "il2cpp_method_get_param_count"));
        il2cpp_.classGetMethodFromName = reinterpret_cast<ClassGetMethodFn>(GetProcAddress(ga, "il2cpp_class_get_method_from_name"));
        il2cpp_.resolveIcall = reinterpret_cast<ResolveIcallFn>(GetProcAddress(ga, "il2cpp_resolve_icall"));
        il2cpp_.findField = reinterpret_cast<FieldFromNameFn>(GetProcAddress(ga, "il2cpp_class_get_field_from_name"));
        il2cpp_.fieldType = reinterpret_cast<FieldGetTypeFn>(GetProcAddress(ga, "il2cpp_field_get_type"));
        il2cpp_.fieldFlags = reinterpret_cast<FieldGetFlagsFn>(GetProcAddress(ga, "il2cpp_field_get_flags"));
        il2cpp_.fieldOffset = reinterpret_cast<FieldGetOffsetFn>(GetProcAddress(ga, "il2cpp_field_get_offset"));
        il2cpp_.fieldGetValue = reinterpret_cast<FieldGetValueFn>(GetProcAddress(ga, "il2cpp_field_get_value"));
        il2cpp_.typeCode = reinterpret_cast<TypeGetCodeFn>(GetProcAddress(ga, "il2cpp_type_get_type"));

        if (!il2cpp_.domainGet || !il2cpp_.assemblyOpen || !il2cpp_.assemblyImage || !il2cpp_.classFromName) {
            return;
        }
        if (!il2cpp_.domainGet()) return;

        // 1. CampusActorController::LateUpdate
        const char* campusAsms[] = { "campus-submodule.Runtime.dll", "campus-submodule.Runtime", "campus-submodule", nullptr };
        void* actorKlass = nullptr;
        for (int i = 0; campusAsms[i] && !actorKlass; ++i) {
            actorKlass = FindClass(campusAsms[i], "Campus.Common", "CampusActorController");
            if (!actorKlass) actorKlass = FindClass(campusAsms[i], "Campus.Common", "CampusVirtualActorController");
        }
        if (actorKlass) {
            il2cpp_.lateUpdateMethod = FindMethod(actorKlass, "LateUpdate", 0);
            if (!il2cpp_.lateUpdateMethod) il2cpp_.lateUpdateMethod = FindMethod(actorKlass, "OnLateUpdate", 0);
            if (il2cpp_.lateUpdateMethod) il2cpp_.lateUpdateCode = il2cpp_.lateUpdateMethod->methodPointer;
        }

        // 2. UnityEngine.CoreModule classes
        void* cameraKlass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Camera");
        if (!cameraKlass) cameraKlass = FindClassOpt("UnityEngine", "UnityEngine", "Camera");
        void* objectKlass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Object");
        if (!objectKlass) objectKlass = FindClassOpt("UnityEngine", "UnityEngine", "Object");
        void* transformKlass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Transform");
        if (!transformKlass) transformKlass = FindClassOpt("UnityEngine", "UnityEngine", "Transform");
        void* componentKlass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Component");
        if (!componentKlass) componentKlass = FindClassOpt("UnityEngine", "UnityEngine", "Component");
        void* managerKlass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine.Rendering", "RenderPipelineManager");
        if (!managerKlass) managerKlass = FindClassOpt("UnityEngine", "UnityEngine.Rendering", "RenderPipelineManager");
        void* pipelineKlass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine.Rendering", "RenderPipeline");
        if (!pipelineKlass) pipelineKlass = FindClassOpt("UnityEngine", "UnityEngine.Rendering", "RenderPipeline");

        if (cameraKlass) {
            il2cpp_.nativeSelf = FindMethod(cameraKlass, "get_fieldOfView_Injected", 1) != nullptr;
            il2cpp_.getMainMethod = FindMethod(cameraKlass, "get_main", 0);
            il2cpp_.getMainCode = il2cpp_.getMainMethod ? il2cpp_.getMainMethod->methodPointer : nullptr;
            il2cpp_.getFovMethod = FindMethod(cameraKlass, "get_fieldOfView", 0);
            il2cpp_.getFovCode = il2cpp_.getFovMethod ? il2cpp_.getFovMethod->methodPointer : nullptr;
            il2cpp_.setFovMethod = FindMethod(cameraKlass, "set_fieldOfView", 1);
            il2cpp_.setFovCode = il2cpp_.setFovMethod ? il2cpp_.setFovMethod->methodPointer : nullptr;
            il2cpp_.getFovIcall = ResolveIcallOpt(
                "UnityEngine.Camera::get_fieldOfView()",
                "UnityEngine.Camera::get_fieldOfView_Injected(System.IntPtr)");
            il2cpp_.setFovIcall = ResolveIcallOpt(
                "UnityEngine.Camera::set_fieldOfView(System.Single)",
                "UnityEngine.Camera::set_fieldOfView_Injected(System.IntPtr,System.Single)");
        }

        if (objectKlass && il2cpp_.nativeSelf && il2cpp_.findField && il2cpp_.fieldType &&
            il2cpp_.fieldFlags && il2cpp_.fieldOffset && il2cpp_.typeCode && il2cpp_.fieldGetValue) {
            void* field = il2cpp_.findField(objectKlass, "m_CachedPtr");
            void* t = field ? il2cpp_.fieldType(field) : nullptr;
            const int code = t ? il2cpp_.typeCode(t) : -1;
            const int off = field ? il2cpp_.fieldOffset(field) : -1;
            if (field && code == 0x18 && (il2cpp_.fieldFlags(field) & 0x10u) == 0 && off >= 0) {
                il2cpp_.cachedPtrField = field;
            }
        }

        if (componentKlass) {
            il2cpp_.getTransformMethod = FindMethod(componentKlass, "get_transform", 0);
            il2cpp_.getTransformCode = il2cpp_.getTransformMethod ? il2cpp_.getTransformMethod->methodPointer : nullptr;
        }

        if (transformKlass) {
            const int vecArgs = il2cpp_.nativeSelf ? 2 : 1;
            const int poseArgs = il2cpp_.nativeSelf ? 3 : 2;
            il2cpp_.setPosMethod = FindMethod(transformKlass, "set_position_Injected", vecArgs);
            il2cpp_.setPosCode = il2cpp_.setPosMethod ? il2cpp_.setPosMethod->methodPointer : nullptr;
            il2cpp_.setPosIcall = ResolveIcallOpt(
                "UnityEngine.Transform::set_position_Injected(UnityEngine.Vector3&)",
                "UnityEngine.Transform::set_position_Injected(System.IntPtr,UnityEngine.Vector3&)");

            il2cpp_.setLocalPosMethod = FindMethod(transformKlass, "set_localPosition_Injected", vecArgs);
            il2cpp_.setLocalPosCode = il2cpp_.setLocalPosMethod ? il2cpp_.setLocalPosMethod->methodPointer : nullptr;
            il2cpp_.setLocalPosIcall = ResolveIcallOpt(
                "UnityEngine.Transform::set_localPosition_Injected(UnityEngine.Vector3&)",
                "UnityEngine.Transform::set_localPosition_Injected(System.IntPtr,UnityEngine.Vector3&)");

            il2cpp_.setRotMethod = FindMethod(transformKlass, "set_rotation_Injected", vecArgs);
            il2cpp_.setRotCode = il2cpp_.setRotMethod ? il2cpp_.setRotMethod->methodPointer : nullptr;
            il2cpp_.setRotIcall = ResolveIcallOpt(
                "UnityEngine.Transform::set_rotation_Injected(UnityEngine.Quaternion&)",
                "UnityEngine.Transform::set_rotation_Injected(System.IntPtr,UnityEngine.Quaternion&)");

            il2cpp_.setWorldPoseMethod = FindMethod(transformKlass, "SetPositionAndRotation_Injected", poseArgs);
            il2cpp_.setWorldPoseCode = il2cpp_.setWorldPoseMethod ? il2cpp_.setWorldPoseMethod->methodPointer : nullptr;
            il2cpp_.setWorldPoseIcall = ResolveIcallOpt(
                "UnityEngine.Transform::SetPositionAndRotation_Injected(UnityEngine.Vector3&,UnityEngine.Quaternion&)",
                "UnityEngine.Transform::SetPositionAndRotation_Injected(System.IntPtr,UnityEngine.Vector3&,UnityEngine.Quaternion&)");
        }

        if (managerKlass) {
            il2cpp_.endCameraMethod = FindMethod(managerKlass, "EndCameraRendering", 2);
            il2cpp_.endCameraCode = il2cpp_.endCameraMethod ? il2cpp_.endCameraMethod->methodPointer : nullptr;
        }
        if (pipelineKlass) {
            il2cpp_.endCameraPipelineMethod = FindMethod(pipelineKlass, "EndCameraRendering", 2);
            il2cpp_.endCameraPipelineCode = il2cpp_.endCameraPipelineMethod
                ? il2cpp_.endCameraPipelineMethod->methodPointer
                : nullptr;
        }

        // 3. CinemachineBrain::PushStateToUnityCamera & CameraState offsets
        if (void* brainKlass = FindClassOpt("Cinemachine", "Cinemachine", "CinemachineBrain")) {
            il2cpp_.pushStateMethod = FindMethod(brainKlass, "PushStateToUnityCamera", 1);
            il2cpp_.pushStateCode = il2cpp_.pushStateMethod ? il2cpp_.pushStateMethod->methodPointer : nullptr;
            if (Il2CppMethodInfo* outCamM = FindMethod(brainKlass, "get_OutputCamera", 0)) {
                il2cpp_.brainGetOutputCamera = reinterpret_cast<GetOutputCameraFn>(outCamM->methodPointer);
            }
            void* stateKlass = FindClassOpt("Cinemachine", "Cinemachine", "CameraState");
            void* lensKlass = FindClassOpt("Cinemachine", "Cinemachine", "LensSettings");
            if (stateKlass && lensKlass && il2cpp_.findField && il2cpp_.fieldOffset) {
                const int offLens = UnboxedOffset(il2cpp_.findField(stateKlass, "<Lens>k__BackingField"));
                const int offLensFov = UnboxedOffset(il2cpp_.findField(lensKlass, "FieldOfView"));
                const int offRawPos = UnboxedOffset(il2cpp_.findField(stateKlass, "<RawPosition>k__BackingField"));
                const int offRawRot = UnboxedOffset(il2cpp_.findField(stateKlass, "<RawOrientation>k__BackingField"));
                const int offDamp = UnboxedOffset(il2cpp_.findField(stateKlass, "<PositionDampingBypass>k__BackingField"));
                const int offPosCorr = UnboxedOffset(il2cpp_.findField(stateKlass, "<PositionCorrection>k__BackingField"));
                const int offRotCorr = UnboxedOffset(il2cpp_.findField(stateKlass, "<OrientationCorrection>k__BackingField"));
                if (offLens >= 0 && offLensFov >= 0 && offRawPos >= 0 && offRawRot >= 0 &&
                    offDamp >= 0 && offPosCorr >= 0 && offRotCorr >= 0) {
                    il2cpp_.offLensFov = offLens + offLensFov;
                    il2cpp_.offRawPos = offRawPos;
                    il2cpp_.offRawRot = offRawRot;
                    il2cpp_.offDamp = offDamp;
                    il2cpp_.offPosCorr = offPosCorr;
                    il2cpp_.offRotCorr = offRotCorr;
                    il2cpp_.hasCinemachineOffsets = true;
                }
            }
        }

        // 4. VL.Rendering.VLDOF::IsActive
        if (void* vldofKlass = FindClassOpt("Unity.RenderPipelines.Universal.Runtime", "VL.Rendering", "VLDOF")) {
            il2cpp_.vldofIsActiveMethod = FindMethod(vldofKlass, "IsActive", 0);
            il2cpp_.vldofIsActiveCode = il2cpp_.vldofIsActiveMethod ? il2cpp_.vldofIsActiveMethod->methodPointer : nullptr;
        }

        il2cppResolved_.store(true, std::memory_order_release);
    }

    bool IsLateUpdateTarget(void* target) const noexcept {
        return target && il2cpp_.lateUpdateCode && target == il2cpp_.lateUpdateCode;
    }

    CameraHookRole ClassifyCameraTarget(void* target) const noexcept {
        if (!target) return CameraHookRole::None;
        if (target == il2cpp_.pushStateCode) return CameraHookRole::PushState;
        if (target == il2cpp_.endCameraCode || target == il2cpp_.endCameraPipelineCode) return CameraHookRole::EndCamera;
        if (target == il2cpp_.vldofIsActiveCode) return CameraHookRole::VldofIsActive;
        if (target == il2cpp_.setPosCode || target == il2cpp_.setPosIcall) return CameraHookRole::TransformWorldPos;
        if (target == il2cpp_.setLocalPosCode || target == il2cpp_.setLocalPosIcall) return CameraHookRole::TransformLocalPos;
        if (target == il2cpp_.setRotCode || target == il2cpp_.setRotIcall) return CameraHookRole::TransformWorldRot;
        if (target == il2cpp_.setWorldPoseCode || target == il2cpp_.setWorldPoseIcall) return CameraHookRole::TransformWorldPose;
        if (target == il2cpp_.getMainCode) return CameraHookRole::CameraGetMain;
        if (target == il2cpp_.getTransformCode) return CameraHookRole::ComponentGetTransform;
        if (target == il2cpp_.getFovCode || target == il2cpp_.getFovIcall) return CameraHookRole::CameraGetFov;
        if (target == il2cpp_.setFovCode || target == il2cpp_.setFovIcall) return CameraHookRole::CameraSetFov;
        return CameraHookRole::None;
    }

    static bool RolePrefersProxyFirst(CameraHookRole role) noexcept {
        switch (role) {
        case CameraHookRole::TransformWorldPos:
        case CameraHookRole::TransformLocalPos:
        case CameraHookRole::TransformWorldRot:
        case CameraHookRole::TransformWorldPose:
        case CameraHookRole::CameraGetMain:
        case CameraHookRole::ComponentGetTransform:
        case CameraHookRole::CameraGetFov:
        case CameraHookRole::CameraSetFov:
            return true;
        default:
            return false;
        }
    }

    // ActorEntry redirection
    void* GetLateUpdateStub() const noexcept { return reinterpret_cast<void*>(&Stub_LateUpdate); }

    void CreateLateUpdateRedirect(void* detour) noexcept {
        lateUpdateSlot_.detour.store(detour, std::memory_order_release);
        lateUpdateSlot_.enabled.store(false, std::memory_order_release);
    }

    bool EnableLateUpdateRedirect() noexcept {
        if (!hasActorEntry_ || !actorEntry_.registerEntry) return false;
        GakuActorEntryBinding binding{};
        binding.abiVersion = GAKU_SERVICE_VERSION;
        binding.structSize = sizeof(binding);
        binding.phase = GAKU_ACTOR_ENTRY_AFTER;
        binding.name = "rehost.actor-lateupdate";
        binding.callback = &OnActorLateUpdateCallback;
        binding.userData = this;
        const GakuStatus st = actorEntry_.registerEntry(actorEntry_.context, &binding);
        if (st != GAKU_OK) {
            LogMsg(GAKU_LOG_WARNING, "GakuLocalifyReHost: gakuloader.actor-entry registerEntry failed (%d)", static_cast<int>(st));
            return false;
        }
        actorEntryRegistered_ = true;
        lateUpdateSlot_.enabled.store(true, std::memory_order_release);
        LogMsg(GAKU_LOG_INFO, "Redirected RE CampusActorController::LateUpdate via gakuloader.actor-entry");
        return true;
    }

    bool DisableLateUpdateRedirect() noexcept {
        lateUpdateSlot_.enabled.store(false, std::memory_order_release);
        if (actorEntryRegistered_ && hasActorEntry_ && actorEntry_.unregisterEntry) {
            actorEntry_.unregisterEntry(actorEntry_.context, GAKU_ACTOR_ENTRY_AFTER);
            actorEntryRegistered_ = false;
        }
        return true;
    }

    // CameraProxy management (for targets where g_hooks.acquire succeeded)
    void* GetProxyDetourForRole(CameraHookRole role) const noexcept {
        switch (role) {
        case CameraHookRole::TransformWorldPos:     return reinterpret_cast<void*>(&Proxy_TransformWorldPos);
        case CameraHookRole::TransformLocalPos:     return reinterpret_cast<void*>(&Proxy_TransformLocalPos);
        case CameraHookRole::TransformWorldRot:     return reinterpret_cast<void*>(&Proxy_TransformWorldRot);
        case CameraHookRole::TransformWorldPose:    return reinterpret_cast<void*>(&Proxy_TransformWorldPose);
        case CameraHookRole::CameraGetMain:         return reinterpret_cast<void*>(&Proxy_CameraGetMain);
        case CameraHookRole::ComponentGetTransform: return reinterpret_cast<void*>(&Proxy_ComponentGetTransform);
        case CameraHookRole::CameraGetFov:          return reinterpret_cast<void*>(&Proxy_CameraGetFov);
        case CameraHookRole::CameraSetFov:          return reinterpret_cast<void*>(&Proxy_CameraSetFov);
        default: return nullptr;
        }
    }

    void CreateCameraProxy(CameraHookRole role, void* reDetour, void* orig) noexcept {
        auto& slot = proxySlots_[static_cast<size_t>(role)];
        slot.detour.store(reDetour, std::memory_order_release);
        slot.orig.store(orig, std::memory_order_release);
        slot.acquired = true;
        slot.enabled.store(false, std::memory_order_release);
    }

    bool EnableCameraProxy(CameraHookRole role, void* target) noexcept {
        auto& slot = proxySlots_[static_cast<size_t>(role)];
        if (!slot.acquired) {
            void* proxy = GetProxyDetourForRole(role);
            if (!proxy || !hooks_ || !hooks_->acquire) return false;
            void* orig = nullptr;
            const GakuStatus st = hooks_->acquire(hooks_->context, target, proxy, &orig);
            if (st != GAKU_OK) return false;
            slot.orig.store(orig, std::memory_order_release);
            slot.acquired = true;
        }
        slot.enabled.store(true, std::memory_order_release);
        return true;
    }

    bool DisableCameraProxy(CameraHookRole role, void* target) noexcept {
        auto& slot = proxySlots_[static_cast<size_t>(role)];
        slot.enabled.store(false, std::memory_order_release);
        if (slot.acquired && hooks_ && hooks_->release) {
            const GakuStatus st = hooks_->release(hooks_->context, target);
            if (st != GAKU_OK) return false;
            slot.acquired = false;
        }
        return true;
    }

    // CameraRedirect management (for targets where g_hooks.acquire returned GAKU_E_CONFLICT)
    bool EnsureCameraCoordinatorConnected() noexcept {
        if (cameraCoordConnected_) return true;
        if (!host_ || !host_->queryService) return false;

        GakuCameraServiceV1 cam{};
        GakuCameraAuthorityServiceV1 auth{};
        GakuRenderCoordinationServiceV1 rc{};
        if (host_->queryService(host_->hostContext, GAKU_SERVICE_CAMERA,
                GAKU_CAMERA_VERSION, sizeof(cam), &cam) != GAKU_OK ||
            !cam.isReady || !cam.getMainCamera || !cam.getTransform || !cam.readState) {
            LogMsg(GAKU_LOG_WARNING, "GakuLocalifyReHost: gakuloader.camera unavailable for camera redirection");
            return false;
        }
        if (host_->queryService(host_->hostContext, GAKU_SERVICE_CAMERA_AUTHORITY,
                GAKU_CAMERA_AUTHORITY_VERSION, sizeof(auth), &auth) != GAKU_OK ||
            !auth.registerProvider || !auth.unregisterProvider || !auth.acquireLease ||
            !auth.confirmRelease || !auth.releaseLease || !auth.submitState || !auth.getSnapshot) {
            LogMsg(GAKU_LOG_WARNING, "GakuLocalifyReHost: gakuloader.camera-authority unavailable for camera redirection");
            return false;
        }
        if (host_->queryService(host_->hostContext, GAKU_SERVICE_RENDER_COORDINATION,
                GAKU_RENDER_COORDINATION_VERSION, sizeof(rc), &rc) != GAKU_OK ||
            !rc.registerObserver || !rc.unregisterObserver) {
            LogMsg(GAKU_LOG_WARNING, "GakuLocalifyReHost: gakuloader.render-coordination unavailable for camera redirection");
            return false;
        }

        camera_ = cam;
        cameraAuthority_ = auth;
        renderCoord_ = rc;

        GakuCameraProviderCallbacksV1 providerCb{};
        providerCb.abiVersion = GAKU_CAMERA_AUTHORITY_VERSION;
        providerCb.structSize = sizeof(providerCb);
        providerCb.providerId = "gkms.re.camera-control";
        providerCb.userData = this;
        providerCb.onReleaseRequested = &OnCameraReleaseRequested;
        providerCb.onAuthorityAvailable = &OnCameraAuthorityAvailable;
        providerCb.onBeforeCameraRender = &OnBeforeCameraRender;
        const GakuStatus regProvSt = cameraAuthority_.registerProvider(cameraAuthority_.context, &providerCb);
        if (regProvSt != GAKU_OK) {
            LogMsg(GAKU_LOG_WARNING, "GakuLocalifyReHost: registerProvider failed (%d)", static_cast<int>(regProvSt));
            return false;
        }
        cameraProviderRegistered_ = true;

        GakuRenderCoordinationCallbacksV1 rcCb{};
        rcCb.abiVersion = GAKU_RENDER_COORDINATION_VERSION;
        rcCb.structSize = sizeof(rcCb);
        rcCb.observerId = "gkms.re.camera-control";
        rcCb.userData = this;
        rcCb.onBeginCameraPre = &OnBeginCameraPre;
        rcCb.onBeginCameraPost = nullptr;
        rcCb.onEndCameraPost = &OnEndCameraPost;
        rcCb.onBeforePushCameraState = &OnBeforePushCameraState;
        rcCb.onAfterPushCameraState = nullptr;
        const GakuStatus regObsSt = renderCoord_.registerObserver(renderCoord_.context, &rcCb);
        if (regObsSt != GAKU_OK) {
            LogMsg(GAKU_LOG_WARNING, "GakuLocalifyReHost: renderCoord registerObserver failed (%d)", static_cast<int>(regObsSt));
            cameraAuthority_.unregisterProvider(cameraAuthority_.context);
            cameraProviderRegistered_ = false;
            return false;
        }
        renderCoordRegistered_ = true;
        cameraCoordConnected_ = true;
        cameraCoordMode_.store(true, std::memory_order_release);
        LogMsg(GAKU_LOG_INFO, "Connected RE camera-control redirection via CameraAuthority + RenderCoordination");
        return true;
    }

    void* GetStubForRole(CameraHookRole role) const noexcept {
        switch (role) {
        case CameraHookRole::PushState:             return reinterpret_cast<void*>(&Stub_PushState);
        case CameraHookRole::EndCamera:             return reinterpret_cast<void*>(&Stub_EndCameraRendering);
        case CameraHookRole::VldofIsActive:         return reinterpret_cast<void*>(&Stub_VldofIsActive);
        case CameraHookRole::TransformWorldPos:
        case CameraHookRole::TransformLocalPos:
        case CameraHookRole::TransformWorldRot:     return reinterpret_cast<void*>(&Stub_TransformVec3);
        case CameraHookRole::TransformWorldPose:    return reinterpret_cast<void*>(&Stub_TransformPose);
        case CameraHookRole::CameraGetMain:         return reinterpret_cast<void*>(&Stub_GetMainCamera);
        case CameraHookRole::ComponentGetTransform: return reinterpret_cast<void*>(&Stub_GetTransform);
        case CameraHookRole::CameraGetFov:          return reinterpret_cast<void*>(&Stub_GetFov);
        case CameraHookRole::CameraSetFov:          return reinterpret_cast<void*>(&Stub_SetFov);
        default: return nullptr;
        }
    }

    void CreateCameraRedirect(CameraHookRole role, void* reDetour, void* target) noexcept {
        auto& slot = redirectSlots_[static_cast<size_t>(role)];
        slot.detour.store(reDetour, std::memory_order_release);
        slot.enabled.store(false, std::memory_order_release);
        if (role == CameraHookRole::EndCamera) {
            endCameraIsPipeline_ = (target && target == il2cpp_.endCameraPipelineCode &&
                                    target != il2cpp_.endCameraCode);
        }
    }

    void EnableCameraRedirect(CameraHookRole role) noexcept {
        redirectSlots_[static_cast<size_t>(role)].enabled.store(true, std::memory_order_release);
    }

    void DisableCameraRedirect(CameraHookRole role) noexcept {
        redirectSlots_[static_cast<size_t>(role)].enabled.store(false, std::memory_order_release);
        if (!HasAnyActiveCameraHook()) {
            ReleaseLeaseIfHeld(GAKU_CAMERA_RELEASE_RESTORE_NATIVE);
        }
    }

    void ReleaseCameraControlBeforeShutdown() noexcept {
        ReleaseLeaseIfHeld(GAKU_CAMERA_RELEASE_RESTORE_NATIVE);
        DisableLateUpdateRedirect();
    }

    void ShutdownAfterManaged() noexcept {
        ReleaseLeaseIfHeld(GAKU_CAMERA_RELEASE_RESTORE_NATIVE);
        DisableLateUpdateRedirect();
        if (renderCoordRegistered_ && renderCoord_.unregisterObserver) {
            renderCoord_.unregisterObserver(renderCoord_.context);
            renderCoordRegistered_ = false;
        }
        if (cameraProviderRegistered_ && cameraAuthority_.unregisterProvider) {
            cameraAuthority_.unregisterProvider(cameraAuthority_.context);
            cameraProviderRegistered_ = false;
        }
        cameraCoordConnected_ = false;
        cameraCoordMode_.store(false, std::memory_order_release);
    }

private:
    struct Vec3 { float x, y, z; };
    struct Quat { float x, y, z, w; };

    struct HookSlot {
        std::atomic<void*> detour{nullptr};
        std::atomic<void*> orig{nullptr};
        std::atomic<bool> enabled{false};
        bool acquired{false};
    };

    using DomainGetFn = void* (*)();
    using AssemblyOpenFn = void* (*)(void*, const char*);
    using AssemblyImageFn = void* (*)(void*);
    using ClassFromNameFn = void* (*)(void*, const char*, const char*);
    using ClassGetMethodsFn = void* (*)(void*, void**);
    using MethodGetNameFn = const char* (*)(void*);
    using MethodGetParamCountFn = int (*)(void*);
    using ClassGetMethodFn = Il2CppMethodInfo* (*)(void*, const char*, int);
    using ResolveIcallFn = void* (*)(const char*);
    using FieldFromNameFn = void* (*)(void*, const char*);
    using FieldGetTypeFn = void* (*)(void*);
    using FieldGetFlagsFn = uint32_t (*)(void*);
    using FieldGetOffsetFn = int (*)(void*);
    using FieldGetValueFn = void (*)(void*, void*, void*);
    using TypeGetCodeFn = int (*)(void*);
    using GetOutputCameraFn = void* (*)(void*, void*);

    struct Il2CppSymbols {
        DomainGetFn domainGet{nullptr};
        AssemblyOpenFn assemblyOpen{nullptr};
        AssemblyImageFn assemblyImage{nullptr};
        ClassFromNameFn classFromName{nullptr};
        ClassGetMethodsFn classGetMethods{nullptr};
        MethodGetNameFn methodGetName{nullptr};
        MethodGetParamCountFn methodGetParamCount{nullptr};
        ClassGetMethodFn classGetMethodFromName{nullptr};
        ResolveIcallFn resolveIcall{nullptr};
        FieldFromNameFn findField{nullptr};
        FieldGetTypeFn fieldType{nullptr};
        FieldGetFlagsFn fieldFlags{nullptr};
        FieldGetOffsetFn fieldOffset{nullptr};
        FieldGetValueFn fieldGetValue{nullptr};
        TypeGetCodeFn typeCode{nullptr};
        GetOutputCameraFn brainGetOutputCamera{nullptr};

        bool nativeSelf{false};
        void* cachedPtrField{nullptr};

        Il2CppMethodInfo* lateUpdateMethod{nullptr};
        void* lateUpdateCode{nullptr};

        Il2CppMethodInfo* pushStateMethod{nullptr};
        void* pushStateCode{nullptr};

        Il2CppMethodInfo* vldofIsActiveMethod{nullptr};
        void* vldofIsActiveCode{nullptr};

        Il2CppMethodInfo* endCameraMethod{nullptr};
        void* endCameraCode{nullptr};
        Il2CppMethodInfo* endCameraPipelineMethod{nullptr};
        void* endCameraPipelineCode{nullptr};

        Il2CppMethodInfo* getMainMethod{nullptr};
        void* getMainCode{nullptr};
        Il2CppMethodInfo* getTransformMethod{nullptr};
        void* getTransformCode{nullptr};

        Il2CppMethodInfo* getFovMethod{nullptr};
        void* getFovCode{nullptr};
        void* getFovIcall{nullptr};
        Il2CppMethodInfo* setFovMethod{nullptr};
        void* setFovCode{nullptr};
        void* setFovIcall{nullptr};

        Il2CppMethodInfo* setPosMethod{nullptr};
        void* setPosCode{nullptr};
        void* setPosIcall{nullptr};

        Il2CppMethodInfo* setLocalPosMethod{nullptr};
        void* setLocalPosCode{nullptr};
        void* setLocalPosIcall{nullptr};

        Il2CppMethodInfo* setRotMethod{nullptr};
        void* setRotCode{nullptr};
        void* setRotIcall{nullptr};

        Il2CppMethodInfo* setWorldPoseMethod{nullptr};
        void* setWorldPoseCode{nullptr};
        void* setWorldPoseIcall{nullptr};

        int offLensFov{0};
        int offRawPos{0};
        int offRawRot{0};
        int offDamp{0};
        int offPosCorr{0};
        int offRotCorr{0};
        bool hasCinemachineOffsets{false};
    };

    static ReHookBridge*& ActiveInstance() noexcept {
        static ReHookBridge* instance = nullptr;
        return instance;
    }

public:
    void SetAsActiveInstance() noexcept { ActiveInstance() = this; }

private:
    void LogMsg(GakuLogLevel level, const char* fmt, ...) const {
        if (!logFn_) return;
        char buf[1024]{};
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);
        logFn_(level, buf);
    }

    void* FindClass(const char* assemblyName, const char* ns, const char* name) const {
        void* domain = il2cpp_.domainGet ? il2cpp_.domainGet() : nullptr;
        if (!domain) return nullptr;
        void* assembly = il2cpp_.assemblyOpen(domain, assemblyName);
        if (!assembly) return nullptr;
        void* image = il2cpp_.assemblyImage(assembly);
        if (!image) return nullptr;
        return il2cpp_.classFromName(image, ns, name);
    }

    void* FindClassOpt(const char* asmBase, const char* ns, const char* name) const {
        const std::string withDll = std::string(asmBase) + ".dll";
        if (void* k = FindClass(withDll.c_str(), ns, name)) return k;
        return FindClass(asmBase, ns, name);
    }

    Il2CppMethodInfo* FindMethod(void* klass, const char* methodName, int argsCount) const {
        if (!klass || !methodName) return nullptr;
        if (argsCount >= 0 && il2cpp_.classGetMethodFromName) {
            Il2CppMethodInfo* m = il2cpp_.classGetMethodFromName(klass, methodName, argsCount);
            if (m && m->methodPointer) return m;
        }
        if (il2cpp_.classGetMethods && il2cpp_.methodGetName) {
            void* iter = nullptr;
            while (void* method = il2cpp_.classGetMethods(klass, &iter)) {
                const char* n = il2cpp_.methodGetName(method);
                if (n && std::strcmp(n, methodName) == 0) {
                    if (argsCount < 0 ||
                        (il2cpp_.methodGetParamCount && il2cpp_.methodGetParamCount(method) == argsCount)) {
                        auto* m = reinterpret_cast<Il2CppMethodInfo*>(method);
                        if (m->methodPointer) return m;
                    }
                }
            }
        }
        return nullptr;
    }

    void* ResolveIcallOpt(const char* legacy, const char* current) const {
        if (!il2cpp_.resolveIcall) return nullptr;
        const char* sig = il2cpp_.nativeSelf ? current : legacy;
        if (!sig) return nullptr;
        if (void* full = il2cpp_.resolveIcall(sig)) return full;
        const char* args = std::strchr(sig, '(');
        if (!args) return nullptr;
        const std::string shortName(sig, static_cast<size_t>(args - sig));
        return il2cpp_.resolveIcall(shortName.c_str());
    }

    int UnboxedOffset(void* field) const {
        if (!il2cpp_.fieldOffset || !field) return -1;
        const int off = il2cpp_.fieldOffset(field);
        return off >= 16 ? off - 16 : off;
    }

    void* SelfPtr(void* managed) const noexcept {
        if (!managed) return nullptr;
        if (!il2cpp_.nativeSelf) return managed;
        if (!il2cpp_.cachedPtrField || !il2cpp_.fieldGetValue) return nullptr;
        void* native = nullptr;
        il2cpp_.fieldGetValue(managed, il2cpp_.cachedPtrField, &native);
        return native;
    }

    bool IsOnMainThread() const noexcept {
        return mainThread_ && mainThread_->isMainThread &&
            mainThread_->isMainThread(mainThread_->context) != 0;
    }

    static Quat NormalizeQuat(Quat q) noexcept {
        const float n = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        if (!std::isfinite(n) || n < 1e-12f) return {0.f, 0.f, 0.f, 1.f};
        const float inv = 1.0f / std::sqrt(n);
        return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
    }

    static bool Vec3Differs(const Vec3& a, const Vec3& b) noexcept {
        return std::memcmp(&a, &b, sizeof(Vec3)) != 0;
    }

    static bool QuatDiffers(const Quat& a, const Quat& b) noexcept {
        return std::memcmp(&a, &b, sizeof(Quat)) != 0;
    }

    bool HasAnyActiveCameraHook() const noexcept {
        for (size_t i = 1; i < static_cast<size_t>(CameraHookRole::Count); ++i) {
            if (redirectSlots_[i].enabled.load(std::memory_order_acquire)) return true;
        }
        return false;
    }

    bool IsMainCameraForRole(void* camera, uint32_t role) const noexcept {
        if (!camera) return false;
        if (role == GAKU_CAMERA_ROLE_NORMAL_MAIN) return true;
        if (role != GAKU_CAMERA_ROLE_UNKNOWN) return false;
        if (camera_.getMainCamera) {
            void* mainCam = nullptr;
            if (camera_.getMainCamera(camera_.context, &mainCam) == GAKU_OK && mainCam == camera) {
                return true;
            }
        }
        return false;
    }

    void* GetMainCameraSafe() const noexcept {
        if (!camera_.getMainCamera) return nullptr;
        void* cam = nullptr;
        if (camera_.getMainCamera(camera_.context, &cam) == GAKU_OK) return cam;
        return nullptr;
    }

    bool QueryAnotherPluginOwnsLease() noexcept {
        if (activeLeaseId_ != 0) {
            otherOwnsLease_.store(false, std::memory_order_release);
            return false;
        }
        if (!cameraAuthority_.getSnapshot) return false;
        GakuCameraAuthoritySnapshotV1 snap{};
        snap.abiVersion = GAKU_CAMERA_AUTHORITY_VERSION;
        snap.structSize = sizeof(snap);
        if (cameraAuthority_.getSnapshot(cameraAuthority_.context, sizeof(snap), &snap) != GAKU_OK) {
            return false;
        }
        const bool busy = (snap.activeLeaseState == GAKU_CAMERA_LEASE_ACTIVE ||
                           snap.activeLeaseState == GAKU_CAMERA_LEASE_PENDING ||
                           snap.pendingLeaseId != 0);
        otherOwnsLease_.store(busy, std::memory_order_release);
        return busy;
    }

    bool EnsureLeaseAcquired(void* camera) noexcept {
        if (activeLeaseId_ != 0) return true;
        if (!cameraAuthority_.acquireLease) return false;
        void* targetCam = camera ? camera : GetMainCameraSafe();
        uint64_t leaseId = 0;
        uint32_t leaseState = GAKU_CAMERA_LEASE_NONE;
        uint64_t epoch = 0;
        constexpr uint32_t kFullMask =
            GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS | GAKU_CAMERA_RES_FOCUS | GAKU_CAMERA_RES_CINEMACHINE;
        const GakuStatus st = cameraAuthority_.acquireLease(
            cameraAuthority_.context, targetCam, kFullMask,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &leaseId, &leaseState, &epoch);
        if (st == GAKU_OK && leaseState == GAKU_CAMERA_LEASE_ACTIVE && leaseId != 0) {
            activeLeaseId_ = leaseId;
            reHoldsActiveLease_.store(true, std::memory_order_release);
            otherOwnsLease_.store(false, std::memory_order_release);
            return true;
        }
        if (st == GAKU_E_CONFLICT || st == GAKU_E_CAMERA_PENDING_BUSY) {
            otherOwnsLease_.store(true, std::memory_order_release);
        }
        return false;
    }

    void ReleaseLeaseIfHeld(uint32_t releaseMode) noexcept {
        const uint64_t leaseId = activeLeaseId_;
        activeLeaseId_ = 0;
        reHoldsActiveLease_.store(false, std::memory_order_release);
        hasCustomNearClip_ = false;
        customNearClip_ = 0.0f;
        pushedThisFrame_ = false;
        if (leaseId != 0 && cameraAuthority_.releaseLease) {
            cameraAuthority_.releaseLease(cameraAuthority_.context, leaseId, releaseMode);
        }
    }

    bool ProbeVldofSuppressed() const noexcept {
        const auto& slot = redirectSlots_[static_cast<size_t>(CameraHookRole::VldofIsActive)];
        if (!slot.enabled.load(std::memory_order_acquire) || !il2cpp_.vldofIsActiveMethod) {
            return false;
        }
        void* detour = slot.detour.load(std::memory_order_acquire);
        if (!detour) return false;
        using VldofFn = uint8_t (*)(void*, void*);
        return reinterpret_cast<VldofFn>(detour)(nullptr, il2cpp_.vldofIsActiveMethod) == 0;
    }

    void SubmitPoseAndLens(Vec3 pos, Quat rot, float fov, bool suppressCinemachine) noexcept {
        if (activeLeaseId_ == 0 || !cameraAuthority_.submitState) return;
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return;
        const Quat normRot = NormalizeQuat(rot);

        GakuCameraDesiredStateV1 desired{};
        desired.abiVersion = GAKU_CAMERA_AUTHORITY_VERSION;
        desired.structSize = sizeof(desired);
        desired.resourceMask = GAKU_CAMERA_RES_POSE;
        desired.position[0] = pos.x;
        desired.position[1] = pos.y;
        desired.position[2] = pos.z;
        desired.rotation[0] = normRot.x;
        desired.rotation[1] = normRot.y;
        desired.rotation[2] = normRot.z;
        desired.rotation[3] = normRot.w;

        if (std::isfinite(fov) && fov >= 1.0f && fov <= 179.0f) {
            desired.resourceMask |= GAKU_CAMERA_RES_LENS;
            desired.fov = fov;
        }
        if (hasCustomNearClip_ && std::isfinite(customNearClip_) && customNearClip_ > 0.0f) {
            desired.resourceMask |= GAKU_CAMERA_RES_LENS;
            desired.nearClipPlane = customNearClip_;
            desired.farClipPlane = 0.0f;
            desired.stateFlags |= GAKU_CAMERA_STATE_HAS_CLIP;
        }

        desired.suppressMask = suppressCinemachine ? GAKU_CAMERA_RES_CINEMACHINE : 0u;
        if (ProbeVldofSuppressed()) {
            desired.suppressMask |= GAKU_CAMERA_RES_FOCUS;
        }

        const GakuStatus st = cameraAuthority_.submitState(cameraAuthority_.context, activeLeaseId_, &desired);
        if (st == GAKU_E_CAMERA_STALE_LEASE) {
            activeLeaseId_ = 0;
            reHoldsActiveLease_.store(false, std::memory_order_release);
            hasCustomNearClip_ = false;
            customNearClip_ = 0.0f;
        }
    }

    void HandleBeginCameraPre(void* camera, uint32_t role) noexcept {
        if (!IsMainCameraForRole(camera, role)) return;
        if (QueryAnotherPluginOwnsLease()) return;

        // If Camera::get_main was redirected (not proxied), invoke Main detour so RE captures camera.
        const auto& mainSlot = redirectSlots_[static_cast<size_t>(CameraHookRole::CameraGetMain)];
        if (mainSlot.enabled.load(std::memory_order_acquire) && il2cpp_.getMainMethod) {
            if (void* detour = mainSlot.detour.load(std::memory_order_acquire)) {
                using GetMainFn = void* (*)(void*);
                reinterpret_cast<GetMainFn>(detour)(il2cpp_.getMainMethod);
            }
        }
        const auto& trSlot = redirectSlots_[static_cast<size_t>(CameraHookRole::ComponentGetTransform)];
        if (trSlot.enabled.load(std::memory_order_acquire) && il2cpp_.getTransformMethod) {
            if (void* detour = trSlot.detour.load(std::memory_order_acquire)) {
                using GetTransformFn = void* (*)(void*, void*);
                reinterpret_cast<GetTransformFn>(detour)(camera, il2cpp_.getTransformMethod);
            }
        }

        // Non-Cinemachine scene startup detection: if PushStateToUnityCamera didn't run this frame
        // and ReHost doesn't yet hold the lease, probe SetPositionAndRotation_Injected once.
        if (activeLeaseId_ == 0 && !pushedThisFrame_) {
            const auto& poseSlot = redirectSlots_[static_cast<size_t>(CameraHookRole::TransformWorldPose)];
            if (poseSlot.enabled.load(std::memory_order_acquire) && il2cpp_.setWorldPoseMethod &&
                camera_.readState && camera_.getTransform) {
                void* detour = poseSlot.detour.load(std::memory_order_acquire);
                void* tr = nullptr;
                GakuCameraStateV1 cur{};
                cur.abiVersion = GAKU_CAMERA_VERSION;
                cur.structSize = sizeof(cur);
                if (detour &&
                    camera_.readState(camera_.context, camera, sizeof(cur), &cur) == GAKU_OK &&
                    camera_.getTransform(camera_.context, camera, &tr) == GAKU_OK && tr) {
                    void* trSelf = SelfPtr(tr);
                    if (trSelf) {
                        const Vec3 origPos{cur.position[0], cur.position[1], cur.position[2]};
                        const Quat origRot{cur.rotation[0], cur.rotation[1], cur.rotation[2], cur.rotation[3]};
                        Vec3 pos = origPos;
                        Quat rot = origRot;
                        using WorldPoseFn = void (*)(void*, Vec3*, Quat*, void*);
                        reinterpret_cast<WorldPoseFn>(detour)(trSelf, &pos, &rot, il2cpp_.setWorldPoseMethod);
                        if (Vec3Differs(pos, origPos) || QuatDiffers(rot, origRot)) {
                            if (EnsureLeaseAcquired(camera)) {
                                SubmitPoseAndLens(pos, rot, cur.fov, false);
                                pushedThisFrame_ = true;
                            }
                        }
                    }
                }
            }
        }
    }

    void HandleBeforePushCameraState(void* brain, void* cameraState) noexcept {
        const auto& pushSlot = redirectSlots_[static_cast<size_t>(CameraHookRole::PushState)];
        if (!pushSlot.enabled.load(std::memory_order_acquire) || !il2cpp_.hasCinemachineOffsets ||
            !cameraState || !il2cpp_.pushStateMethod) {
            return;
        }
        void* detour = pushSlot.detour.load(std::memory_order_acquire);
        if (!detour) return;

        if (QueryAnotherPluginOwnsLease()) return;

        void* mainCam = GetMainCameraSafe();
        if (brain && il2cpp_.brainGetOutputCamera && mainCam) {
            void* outCam = il2cpp_.brainGetOutputCamera(brain, nullptr);
            if (outCam && outCam != mainCam) return;
        }

        auto* base = static_cast<unsigned char*>(cameraState);
        auto* pDamp = reinterpret_cast<Vec3*>(base + il2cpp_.offDamp);
        auto* pPos = reinterpret_cast<Vec3*>(base + il2cpp_.offRawPos);
        auto* pRot = reinterpret_cast<Quat*>(base + il2cpp_.offRawRot);
        auto* pFov = reinterpret_cast<float*>(base + il2cpp_.offLensFov);

        const Vec3 origDamp = *pDamp;
        const Vec3 origPos = *pPos;
        const Quat origRot = *pRot;
        const float origFov = *pFov;

        // Write a non-zero sentinel to PositionDampingBypass so we can tell definitively
        // whether RE's Push() actually took ownership of CameraState this frame.
        constexpr Vec3 kSentinelDamp{1.2345e-4f, -2.3456e-4f, 3.4567e-4f};
        *pDamp = kSentinelDamp;

        tls_pushCapture_.owner = this;
        tls_pushCapture_.active = true;
        tls_pushCapture_.captured = false;

        using PushFn = void (*)(void*, void*, void*);
        reinterpret_cast<PushFn>(detour)(brain, cameraState, il2cpp_.pushStateMethod);

        tls_pushCapture_.active = false;
        const bool fromStub = tls_pushCapture_.captured;
        const Vec3 afterDamp = fromStub ? tls_pushCapture_.damp : *pDamp;
        const Vec3 afterPos = fromStub ? tls_pushCapture_.rawPos : *pPos;
        const Quat afterRot = fromStub ? tls_pushCapture_.rawRot : *pRot;
        const float afterFov = fromStub ? tls_pushCapture_.lensFov : *pFov;

        const bool dampZeroed = (afterDamp.x == 0.0f && afterDamp.y == 0.0f && afterDamp.z == 0.0f);
        const bool poseOrLensChanged = Vec3Differs(afterPos, origPos) ||
            QuatDiffers(afterRot, origRot) || (afterFov != origFov);
        const bool reActive = dampZeroed || poseOrLensChanged;

        *pDamp = origDamp;

        if (!reActive) {
            if (activeLeaseId_ != 0) {
                ReleaseLeaseIfHeld(GAKU_CAMERA_RELEASE_RESTORE_NATIVE);
            }
            return;
        }

        if (!EnsureLeaseAcquired(mainCam)) return;

        // Also update the in-flight CameraState for the current frame since CameraCoordinator
        // runs Detour_PushStateToUnityCamera enforcement prior to RenderCoordination callbacks.
        if (std::isfinite(afterPos.x) && std::isfinite(afterPos.y) && std::isfinite(afterPos.z)) {
            *pPos = afterPos;
        }
        *pRot = NormalizeQuat(afterRot);
        if (std::isfinite(afterFov) && afterFov >= 1.0f && afterFov <= 179.0f) {
            *pFov = afterFov;
        }
        *pDamp = {0.0f, 0.0f, 0.0f};
        *reinterpret_cast<Vec3*>(base + il2cpp_.offPosCorr) = {0.0f, 0.0f, 0.0f};
        *reinterpret_cast<Quat*>(base + il2cpp_.offRotCorr) = {0.0f, 0.0f, 0.0f, 1.0f};

        SubmitPoseAndLens(afterPos, afterRot, afterFov, true);
        pushedThisFrame_ = true;
    }

    void HandleBeforeCameraRender(uint64_t leaseId, void* camera) noexcept {
        if (leaseId == 0 || leaseId != activeLeaseId_) return;
        if (pushedThisFrame_) {
            pushedThisFrame_ = false;
            return;
        }

        // Non-Cinemachine fallback: invoke SetPositionAndRotation_Injected detour so Tick()+Pose() still run.
        const auto& poseSlot = redirectSlots_[static_cast<size_t>(CameraHookRole::TransformWorldPose)];
        if (!poseSlot.enabled.load(std::memory_order_acquire) || !il2cpp_.setWorldPoseMethod ||
            !camera_.readState || !camera_.getTransform) {
            return;
        }
        void* detour = poseSlot.detour.load(std::memory_order_acquire);
        if (!detour) return;

        GakuCameraStateV1 cur{};
        cur.abiVersion = GAKU_CAMERA_VERSION;
        cur.structSize = sizeof(cur);
        if (camera_.readState(camera_.context, camera, sizeof(cur), &cur) != GAKU_OK) return;
        void* tr = nullptr;
        if (camera_.getTransform(camera_.context, camera, &tr) != GAKU_OK || !tr) return;
        void* trSelf = SelfPtr(tr);
        if (!trSelf) return;

        const Vec3 testPos{cur.position[0] + 1.0e-4f, cur.position[1], cur.position[2]};
        Vec3 pos = testPos;
        Quat rot{cur.rotation[0], cur.rotation[1], cur.rotation[2], cur.rotation[3]};
        using WorldPoseFn = void (*)(void*, Vec3*, Quat*, void*);
        reinterpret_cast<WorldPoseFn>(detour)(trSelf, &pos, &rot, il2cpp_.setWorldPoseMethod);

        if (!Vec3Differs(pos, testPos) &&
            !QuatDiffers(rot, Quat{cur.rotation[0], cur.rotation[1], cur.rotation[2], cur.rotation[3]})) {
            // RE did not overwrite the test perturbation -> RE is no longer overriding.
            ReleaseLeaseIfHeld(GAKU_CAMERA_RELEASE_RESTORE_NATIVE);
            return;
        }

        SubmitPoseAndLens(pos, rot, cur.fov, false);
    }

    void HandleEndCameraPost(void* camera, uint32_t role) noexcept {
        if (!IsMainCameraForRole(camera, role)) return;
        pushedThisFrame_ = false;

        if (activeLeaseId_ == 0) return;

        const auto& endSlot = redirectSlots_[static_cast<size_t>(CameraHookRole::EndCamera)];
        Il2CppMethodInfo* methodInfo = endCameraIsPipeline_ ? il2cpp_.endCameraPipelineMethod : il2cpp_.endCameraMethod;
        if (!methodInfo) methodInfo = il2cpp_.endCameraMethod ? il2cpp_.endCameraMethod : il2cpp_.endCameraPipelineMethod;
        if (!endSlot.enabled.load(std::memory_order_acquire) || !methodInfo) return;

        void* detour = endSlot.detour.load(std::memory_order_acquire);
        if (!detour) return;

        GakuCameraStateV1 beforeState{};
        beforeState.abiVersion = GAKU_CAMERA_VERSION;
        beforeState.structSize = sizeof(beforeState);
        const bool hadBefore = camera_.readState &&
            (camera_.readState(camera_.context, camera, sizeof(beforeState), &beforeState) == GAKU_OK);

        using EndCameraFn = void (*)(void*, void*, void*);
        reinterpret_cast<EndCameraFn>(detour)(nullptr, camera, methodInfo);

        GakuCameraStateV1 afterState{};
        afterState.abiVersion = GAKU_CAMERA_VERSION;
        afterState.structSize = sizeof(afterState);
        if (camera_.readState &&
            camera_.readState(camera_.context, camera, sizeof(afterState), &afterState) == GAKU_OK) {
            if (std::isfinite(afterState.nearClipPlane) && afterState.nearClipPlane > 0.0f &&
                (afterState.nearClipPlane < 0.01f ||
                 (hadBefore && afterState.nearClipPlane != beforeState.nearClipPlane))) {
                customNearClip_ = afterState.nearClipPlane;
                hasCustomNearClip_ = true;
            }
        }
    }

    void HandleReleaseRequested(uint64_t leaseId, uint32_t) noexcept {
        if (activeLeaseId_ == leaseId) {
            activeLeaseId_ = 0;
            reHoldsActiveLease_.store(false, std::memory_order_release);
            hasCustomNearClip_ = false;
            customNearClip_ = 0.0f;
            pushedThisFrame_ = false;
        }
        otherOwnsLease_.store(true, std::memory_order_release);
        if (cameraAuthority_.confirmRelease) {
            cameraAuthority_.confirmRelease(cameraAuthority_.context, leaseId, GAKU_OK);
        }
    }

    void HandleAuthorityAvailable(uint64_t) noexcept {
        otherOwnsLease_.store(false, std::memory_order_release);
        pushedThisFrame_ = false;
    }

    // ---- Static C ABI callbacks & stubs ----

    static void OnActorLateUpdateCallback(void* userData, void* actor) {
        auto* self = static_cast<ReHookBridge*>(userData);
        if (!self || !actor) return;
        if (!self->lateUpdateSlot_.enabled.load(std::memory_order_acquire)) return;
        void* detour = self->lateUpdateSlot_.detour.load(std::memory_order_acquire);
        if (!detour || !self->il2cpp_.lateUpdateMethod) return;
        using LateUpdateFn = void (*)(void*, void*);
        reinterpret_cast<LateUpdateFn>(detour)(actor, self->il2cpp_.lateUpdateMethod);
    }

    static void GAKU_CALL OnCameraReleaseRequested(void* userData, uint64_t leaseId, uint32_t releaseMode) {
        if (auto* self = static_cast<ReHookBridge*>(userData)) {
            self->HandleReleaseRequested(leaseId, releaseMode);
        }
    }

    static void GAKU_CALL OnCameraAuthorityAvailable(void* userData, uint64_t epoch) {
        if (auto* self = static_cast<ReHookBridge*>(userData)) {
            self->HandleAuthorityAvailable(epoch);
        }
    }

    static void GAKU_CALL OnBeforeCameraRender(void* userData, uint64_t leaseId, void* camera) {
        if (auto* self = static_cast<ReHookBridge*>(userData)) {
            self->HandleBeforeCameraRender(leaseId, camera);
        }
    }

    static void GAKU_CALL OnBeginCameraPre(void* userData, void* camera, uint32_t cameraRole) {
        if (auto* self = static_cast<ReHookBridge*>(userData)) {
            self->HandleBeginCameraPre(camera, cameraRole);
        }
    }

    static void GAKU_CALL OnEndCameraPost(void* userData, void* camera, uint32_t cameraRole) {
        if (auto* self = static_cast<ReHookBridge*>(userData)) {
            self->HandleEndCameraPost(camera, cameraRole);
        }
    }

    static void GAKU_CALL OnBeforePushCameraState(
        void* userData, void* brain, void* cameraState, const GakuCameraStateV1*) {
        if (auto* self = static_cast<ReHookBridge*>(userData)) {
            self->HandleBeforePushCameraState(brain, cameraState);
        }
    }

    // No-op / pass-through stubs returned as *original to NativeHooks.cs
    struct PushCaptureState {
        const ReHookBridge* owner{nullptr};
        bool active{false};
        bool captured{false};
        Vec3 damp{};
        Vec3 rawPos{};
        Quat rawRot{};
        float lensFov{0.0f};
    };
    static inline thread_local PushCaptureState tls_pushCapture_{};

    static void Stub_LateUpdate(void*, void*) {}
    static void Stub_PushState(void*, void* outState, void*) {
        if (!tls_pushCapture_.active || !tls_pushCapture_.owner || !outState) return;
        const auto& sym = tls_pushCapture_.owner->il2cpp_;
        if (!sym.hasCinemachineOffsets) return;
        const auto* base = static_cast<const unsigned char*>(outState);
        tls_pushCapture_.damp = *reinterpret_cast<const Vec3*>(base + sym.offDamp);
        tls_pushCapture_.rawPos = *reinterpret_cast<const Vec3*>(base + sym.offRawPos);
        tls_pushCapture_.rawRot = *reinterpret_cast<const Quat*>(base + sym.offRawRot);
        tls_pushCapture_.lensFov = *reinterpret_cast<const float*>(base + sym.offLensFov);
        tls_pushCapture_.captured = true;
    }
    static void Stub_EndCameraRendering(void*, void*, void*) {}
    static uint8_t Stub_VldofIsActive(void*, void*) { return 1; }
    static void Stub_TransformVec3(void*, void*, void*) {}
    static void Stub_TransformPose(void*, void*, void*, void*) {}
    static void Stub_SetFov(void*, float, void*) {}

    static void* Stub_GetMainCamera(void*) {
        auto* self = ActiveInstance();
        return self ? self->GetMainCameraSafe() : nullptr;
    }

    static void* Stub_GetTransform(void* comp, void*) {
        auto* self = ActiveInstance();
        if (!self || !comp || !self->camera_.getTransform) return nullptr;
        void* tr = nullptr;
        if (self->camera_.getTransform(self->camera_.context, comp, &tr) == GAKU_OK) return tr;
        return nullptr;
    }

    static float Stub_GetFov(void* cam, void*) {
        auto* self = ActiveInstance();
        if (!self || !cam || !self->camera_.readState) return 45.0f;
        GakuCameraStateV1 st{};
        st.abiVersion = GAKU_CAMERA_VERSION;
        st.structSize = sizeof(st);
        if (self->camera_.readState(self->camera_.context, cam, sizeof(st), &st) == GAKU_OK) return st.fov;
        return 45.0f;
    }

    // Proxy detours for targets where g_hooks.acquire succeeded
    template<CameraHookRole Role>
    static bool ShouldForwardProxy(const ReHookBridge* self, bool passiveObserver) noexcept {
        if (!self || !self->IsOnMainThread()) return false;
        const auto& slot = self->proxySlots_[static_cast<size_t>(Role)];
        if (!slot.enabled.load(std::memory_order_acquire)) return false;
        if (!self->cameraCoordMode_.load(std::memory_order_acquire)) return true;
        if (passiveObserver) return !self->otherOwnsLease_.load(std::memory_order_acquire);
        return self->reHoldsActiveLease_.load(std::memory_order_acquire);
    }

    static void* Proxy_CameraGetMain(void* methodInfo) {
        auto* self = ActiveInstance();
        const auto& slot = self->proxySlots_[static_cast<size_t>(CameraHookRole::CameraGetMain)];
        using Fn = void* (*)(void*);
        auto orig = reinterpret_cast<Fn>(slot.orig.load(std::memory_order_acquire));
        if (ShouldForwardProxy<CameraHookRole::CameraGetMain>(self, true)) {
            if (auto detour = reinterpret_cast<Fn>(slot.detour.load(std::memory_order_acquire))) {
                return detour(methodInfo ? methodInfo : self->il2cpp_.getMainMethod);
            }
        }
        return orig ? orig(methodInfo) : nullptr;
    }

    static void* Proxy_ComponentGetTransform(void* comp, void* methodInfo) {
        auto* self = ActiveInstance();
        const auto& slot = self->proxySlots_[static_cast<size_t>(CameraHookRole::ComponentGetTransform)];
        using Fn = void* (*)(void*, void*);
        auto orig = reinterpret_cast<Fn>(slot.orig.load(std::memory_order_acquire));
        if (ShouldForwardProxy<CameraHookRole::ComponentGetTransform>(self, true)) {
            if (auto detour = reinterpret_cast<Fn>(slot.detour.load(std::memory_order_acquire))) {
                return detour(comp, methodInfo ? methodInfo : self->il2cpp_.getTransformMethod);
            }
        }
        return orig ? orig(comp, methodInfo) : nullptr;
    }

    static float Proxy_CameraGetFov(void* cam, void* methodInfo) {
        auto* self = ActiveInstance();
        const auto& slot = self->proxySlots_[static_cast<size_t>(CameraHookRole::CameraGetFov)];
        using Fn = float (*)(void*, void*);
        auto orig = reinterpret_cast<Fn>(slot.orig.load(std::memory_order_acquire));
        if (ShouldForwardProxy<CameraHookRole::CameraGetFov>(self, false)) {
            if (auto detour = reinterpret_cast<Fn>(slot.detour.load(std::memory_order_acquire))) {
                return detour(cam, methodInfo ? methodInfo : self->il2cpp_.getFovMethod);
            }
        }
        return orig ? orig(cam, methodInfo) : 45.0f;
    }

    static void Proxy_CameraSetFov(void* cam, float value, void* methodInfo) {
        auto* self = ActiveInstance();
        const auto& slot = self->proxySlots_[static_cast<size_t>(CameraHookRole::CameraSetFov)];
        using Fn = void (*)(void*, float, void*);
        auto orig = reinterpret_cast<Fn>(slot.orig.load(std::memory_order_acquire));
        if (ShouldForwardProxy<CameraHookRole::CameraSetFov>(self, false)) {
            if (auto detour = reinterpret_cast<Fn>(slot.detour.load(std::memory_order_acquire))) {
                detour(cam, value, methodInfo ? methodInfo : self->il2cpp_.setFovMethod);
                return;
            }
        }
        if (orig) orig(cam, value, methodInfo);
    }

    template<CameraHookRole Role>
    static void Proxy_TransformVec3Impl(void* tr, void* vec, void* methodInfo, Il2CppMethodInfo* fallbackMethod) {
        auto* self = ActiveInstance();
        const auto& slot = self->proxySlots_[static_cast<size_t>(Role)];
        using Fn = void (*)(void*, void*, void*);
        auto orig = reinterpret_cast<Fn>(slot.orig.load(std::memory_order_acquire));
        if (ShouldForwardProxy<Role>(self, false)) {
            if (auto detour = reinterpret_cast<Fn>(slot.detour.load(std::memory_order_acquire))) {
                detour(tr, vec, methodInfo ? methodInfo : fallbackMethod);
                return;
            }
        }
        if (orig) orig(tr, vec, methodInfo);
    }

    static void Proxy_TransformWorldPos(void* tr, void* vec, void* methodInfo) {
        auto* self = ActiveInstance();
        Proxy_TransformVec3Impl<CameraHookRole::TransformWorldPos>(
            tr, vec, methodInfo, self ? self->il2cpp_.setPosMethod : nullptr);
    }

    static void Proxy_TransformLocalPos(void* tr, void* vec, void* methodInfo) {
        auto* self = ActiveInstance();
        Proxy_TransformVec3Impl<CameraHookRole::TransformLocalPos>(
            tr, vec, methodInfo, self ? self->il2cpp_.setLocalPosMethod : nullptr);
    }

    static void Proxy_TransformWorldRot(void* tr, void* quat, void* methodInfo) {
        auto* self = ActiveInstance();
        Proxy_TransformVec3Impl<CameraHookRole::TransformWorldRot>(
            tr, quat, methodInfo, self ? self->il2cpp_.setRotMethod : nullptr);
    }

    static void Proxy_TransformWorldPose(void* tr, void* vec, void* quat, void* methodInfo) {
        auto* self = ActiveInstance();
        const auto& slot = self->proxySlots_[static_cast<size_t>(CameraHookRole::TransformWorldPose)];
        using Fn = void (*)(void*, void*, void*, void*);
        auto orig = reinterpret_cast<Fn>(slot.orig.load(std::memory_order_acquire));
        if (ShouldForwardProxy<CameraHookRole::TransformWorldPose>(self, false)) {
            if (auto detour = reinterpret_cast<Fn>(slot.detour.load(std::memory_order_acquire))) {
                detour(tr, vec, quat, methodInfo ? methodInfo : self->il2cpp_.setWorldPoseMethod);
                return;
            }
        }
        if (orig) orig(tr, vec, quat, methodInfo);
    }

    const GakuHostApi* host_{nullptr};
    const GakuRuntimeService* runtime_{nullptr};
    const GakuHookService* hooks_{nullptr};
    const GakuMainThreadService* mainThread_{nullptr};
    LogFn logFn_{nullptr};

    GakuActorEntryService actorEntry_{};
    bool hasActorEntry_{false};
    bool actorEntryRegistered_{false};

    GakuCameraServiceV1 camera_{};
    GakuCameraAuthorityServiceV1 cameraAuthority_{};
    GakuRenderCoordinationServiceV1 renderCoord_{};
    bool cameraCoordConnected_{false};
    bool cameraProviderRegistered_{false};
    bool renderCoordRegistered_{false};
    bool endCameraIsPipeline_{false};

    std::atomic<bool> il2cppResolved_{false};
    std::mutex resolveMutex_;
    Il2CppSymbols il2cpp_{};

    HookSlot lateUpdateSlot_{};
    HookSlot redirectSlots_[static_cast<size_t>(CameraHookRole::Count)]{};
    HookSlot proxySlots_[static_cast<size_t>(CameraHookRole::Count)]{};

    std::atomic<bool> cameraCoordMode_{false};
    std::atomic<bool> reHoldsActiveLease_{false};
    std::atomic<bool> otherOwnsLease_{false};

    uint64_t activeLeaseId_{0};
    bool pushedThisFrame_{false};
    bool hasCustomNearClip_{false};
    float customNearClip_{0.0f};
};

} // namespace GakuLocalifyReHost
