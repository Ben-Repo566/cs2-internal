// pch.h: Precompiled header for CS2 Internal Cheat
#ifndef PCH_H
#define PCH_H

// Windows
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

// DirectX 11
#include <d3d11.h>
#include <dxgi.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

// MinHook (compiled from source)
#include "minhook-master/include/MinHook.h"

// ImGui
#include "imgui-master/imgui.h"
#include "imgui-master/backends/imgui_impl_dx11.h"
#include "imgui-master/backends/imgui_impl_win32.h"

// CS2 Dumps
#include "C:/Users/MSZ/Downloads/output/offsets.hpp"
#include "C:/Users/MSZ/Downloads/output/client_dll.hpp"
#include "C:/Users/MSZ/Downloads/output/buttons.hpp"

// STL
#include <cstdint>
#include <string>
#include <cmath>

// SDK
#include "sdk/structs.h"

#endif //PCH_H
