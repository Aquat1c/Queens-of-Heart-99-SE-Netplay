#pragma once

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "training/TrainingFramebar.h"

namespace qtraining {

using TrainingFramebarProviderFnV1 =
    int(__stdcall*)(TrainingFramebarSnapshotV1* outSnapshot,
                    unsigned long outBytes,
                    void* userData);

using RegisterTrainingFramebarProviderFnV1 =
    void(__stdcall*)(unsigned long apiVersion,
                     TrainingFramebarProviderFnV1 provider,
                     void* userData);

constexpr const char* kRegisterTrainingFramebarProviderExport =
    "EFZDX9_RegisterTrainingFramebarProvider";

constexpr const wchar_t* kTrainingFramebarWrapperModule = L"ddraw.dll";

constexpr unsigned long long kTrainingFramebarRegisterRetryMs = 500ull;

inline int __stdcall trainingFramebarOverlayProviderThunkV1(
        TrainingFramebarSnapshotV1* outSnapshot,
        unsigned long outBytes,
        void*) {
    if (!outSnapshot || outBytes < kTrainingFramebarSnapshotV1BaseSize) return 0;
    TrainingFramebarSnapshotV1 snapshot{};
    if (!trainingFramebar().read(snapshot)) return 0;
    snapshot.structSize = kTrainingFramebarSnapshotV1BaseSize;
    std::memcpy(outSnapshot, &snapshot, kTrainingFramebarSnapshotV1BaseSize);
    return 1;
}

struct TrainingFramebarOverlayBridgeState {
    bool registered = false;
    unsigned long long retryMs = 0ull;
};

inline TrainingFramebarOverlayBridgeState& trainingFramebarOverlayState() {
    static TrainingFramebarOverlayBridgeState state;
    return state;
}

inline bool trainingFramebarOverlayRegistered() {
    return trainingFramebarOverlayState().registered;
}

inline RegisterTrainingFramebarProviderFnV1 trainingFramebarRegisterExport() {
    HMODULE wrapper = GetModuleHandleW(kTrainingFramebarWrapperModule);
    if (!wrapper) return nullptr;
    return reinterpret_cast<RegisterTrainingFramebarProviderFnV1>(
        reinterpret_cast<void*>(
            GetProcAddress(wrapper, kRegisterTrainingFramebarProviderExport)));
}

inline bool trainingFramebarTryRegisterOverlay() {
    TrainingFramebarOverlayBridgeState& state = trainingFramebarOverlayState();
    if (state.registered) return false;
    const unsigned long long now = GetTickCount64();
    if (state.retryMs != 0ull
        && now - state.retryMs < kTrainingFramebarRegisterRetryMs) {
        return false;
    }
    state.retryMs = now;
    const RegisterTrainingFramebarProviderFnV1 registerProvider =
        trainingFramebarRegisterExport();
    if (!registerProvider) return false;
    registerProvider(kTrainingFramebarApiVersion,
                     &trainingFramebarOverlayProviderThunkV1,
                     nullptr);
    state.registered = true;
    return true;
}

inline bool trainingFramebarReleaseOverlay() {
    TrainingFramebarOverlayBridgeState& state = trainingFramebarOverlayState();
    if (!state.registered) return false;
    state.registered = false;
    state.retryMs = 0ull;
    const RegisterTrainingFramebarProviderFnV1 registerProvider =
        trainingFramebarRegisterExport();
    if (!registerProvider) return false;
    registerProvider(kTrainingFramebarApiVersion, nullptr, nullptr);
    return true;
}

}
