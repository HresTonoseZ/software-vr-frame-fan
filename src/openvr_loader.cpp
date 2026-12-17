// Implements the handful of exported OpenVR entry points that openvr.h's
// inline helpers call, by forwarding to the libopenvr_api.so shipped with the
// installed SteamVR. This way FrameFan never bundles a Valve binary and always
// matches the runtime's ABI.

#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include <openvr.h>

namespace {

void* g_lib = nullptr;
bool g_tried = false;

void* load_lib() {
  if (g_tried) return g_lib;
  g_tried = true;
  std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
  const std::string candidates[] = {
      std::getenv("FRAMEFAN_OPENVR_LIB") ? std::getenv("FRAMEFAN_OPENVR_LIB") : "",
      "/opt/steamvr/bin/linuxarm64/libopenvr_api.so",
      home + "/.steam/steam/steamapps/common/SteamVR/bin/linuxarm64/libopenvr_api.so",
      home + "/.local/share/Steam/steamapps/common/SteamVR/bin/linuxarm64/libopenvr_api.so",
      home + "/.steam/steam/steamapps/common/SteamVR/bin/linux64/libopenvr_api.so",
      home + "/.local/share/Steam/steamapps/common/SteamVR/bin/linux64/libopenvr_api.so",
      "libopenvr_api.so",
  };
  for (const std::string& path : candidates) {
    if (path.empty()) continue;
    g_lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (g_lib) {
      std::fprintf(stderr, "[framefan] using %s\n", path.c_str());
      return g_lib;
    }
  }
  std::fprintf(stderr, "[framefan] libopenvr_api.so not found (set FRAMEFAN_OPENVR_LIB)\n");
  return nullptr;
}

template <typename F>
F sym(const char* name) {
  void* lib = load_lib();
  return lib ? reinterpret_cast<F>(dlsym(lib, name)) : nullptr;
}

}  // namespace

namespace vr {

uint32_t VR_InitInternal2(EVRInitError* err, EVRApplicationType type, const char* startup) {
  auto f = sym<uint32_t (*)(EVRInitError*, EVRApplicationType, const char*)>("VR_InitInternal2");
  if (!f) {
    if (err) *err = VRInitError_Init_InstallationNotFound;
    return 0;
  }
  return f(err, type, startup);
}

void VR_ShutdownInternal() {
  if (auto f = sym<void (*)()>("VR_ShutdownInternal")) f();
}

void* VR_GetGenericInterface(const char* version, EVRInitError* err) {
  auto f = sym<void* (*)(const char*, EVRInitError*)>("VR_GetGenericInterface");
  if (!f) {
    if (err) *err = VRInitError_Init_InstallationNotFound;
    return nullptr;
  }
  return f(version, err);
}

bool VR_IsInterfaceVersionValid(const char* version) {
  auto f = sym<bool (*)(const char*)>("VR_IsInterfaceVersionValid");
  return f && f(version);
}

uint32_t VR_GetInitToken() {
  auto f = sym<uint32_t (*)()>("VR_GetInitToken");
  return f ? f() : 0;
}

const char* VR_GetVRInitErrorAsEnglishDescription(EVRInitError error) {
  auto f = sym<const char* (*)(EVRInitError)>("VR_GetVRInitErrorAsEnglishDescription");
  return f ? f(error) : "OpenVR runtime not found";
}

}  // namespace vr
