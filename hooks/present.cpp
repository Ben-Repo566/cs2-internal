// hooks/present.cpp - IDXGISwapChain::Present Hook
#include "pch.h"

// ImGui Win32 handler
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace Hooks {
    // Typedefs
    typedef HRESULT(__stdcall* Present_t)(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags);
    typedef HRESULT(__stdcall* ResizeBuffers_t)(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);
    typedef LRESULT(__stdcall* WndProc_t)(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

    // Original functions
    Present_t oPresent = nullptr;
    ResizeBuffers_t oResizeBuffers = nullptr;
    WndProc_t oWndProc = nullptr;

    // D3D11 objects
    ID3D11Device* g_pDevice = nullptr;
    ID3D11DeviceContext* g_pContext = nullptr;
    ID3D11RenderTargetView* g_pRenderTargetView = nullptr;

    // Window
    HWND g_hWnd = nullptr;

    // State
    bool g_bInitialized = false;
    bool g_bMenuOpen = true;

    // Feature toggles
    bool g_bEspEnabled = true;
    bool g_bEspBoxes = true;
    bool g_bEspHealth = true;
    bool g_bEspNames = true;
    bool g_bEspFovCircle = true;
    bool g_bAimbotEnabled = false;
    bool g_bTriggerbotEnabled = false;

    // Aimbot settings
    float g_fAimbotFov = 5.0f;
    float g_fAimbotSmooth = 5.0f;
    bool g_bAimbotTeamCheck = true;
    bool g_bAimbotRcs = true;
    int g_nAimbotBone = 6; // Head

    // Thread handles
    HANDLE g_hAimbotThread = nullptr;
    HANDLE g_hTriggerbotThread = nullptr;
    bool g_bRunning = true;

    // Forward declarations
    void RenderMenu();
    void RenderESP();
    void RunAimbot();
    void RunTriggerbot();
    DWORD WINAPI AimbotThread(LPVOID lpParam);
    DWORD WINAPI TriggerbotThread(LPVOID lpParam);

    // WndProc hook
    LRESULT CALLBACK hkWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_KEYDOWN && wParam == VK_INSERT) {
            g_bMenuOpen = !g_bMenuOpen;
            return 0;
        }

        if (g_bMenuOpen) {
            if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
                return 0;
            }
        }

        return CallWindowProcA(oWndProc, hWnd, msg, wParam, lParam);
    }

    // Present hook
    HRESULT __stdcall hkPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
        if (!g_bInitialized) {
            // Get device and context
            if (SUCCEEDED(pSwapChain->GetDevice(__uuidof(ID3D11Device), (void**)&g_pDevice))) {
                g_pDevice->GetImmediateContext(&g_pContext);

                // Get window handle
                DXGI_SWAP_CHAIN_DESC desc;
                pSwapChain->GetDesc(&desc);
                g_hWnd = desc.OutputWindow;

                // Create render target view
                ID3D11Texture2D* pBackBuffer = nullptr;
                pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBackBuffer);
                if (pBackBuffer) {
                    g_pDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_pRenderTargetView);
                    pBackBuffer->Release();
                }

                // Hook WndProc
                oWndProc = (WndProc_t)SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);

                // Initialize ImGui
                ImGui::CreateContext();
                ImGuiIO& io = ImGui::GetIO();
                io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
                
                ImGui::StyleColorsDark();
                ImGui_ImplWin32_Init(g_hWnd);
                ImGui_ImplDX11_Init(g_pDevice, g_pContext);

                g_bInitialized = true;
            }
        }

        if (g_bInitialized) {
            // Start ImGui frame
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            // Render menu
            if (g_bMenuOpen) {
                RenderMenu();
            }

            // Render ESP (this is fast, keep in render loop)
            if (g_bEspEnabled) {
                RenderESP();
            }

            // NOTE: Aimbot and Triggerbot run in separate threads now!

            // Render ImGui
            ImGui::Render();
            g_pContext->OMSetRenderTargets(1, &g_pRenderTargetView, nullptr);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        }

        return oPresent(pSwapChain, SyncInterval, Flags);
    }

    // ResizeBuffers hook (handle window resize)
    HRESULT __stdcall hkResizeBuffers(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
        if (g_pRenderTargetView) {
            g_pRenderTargetView->Release();
            g_pRenderTargetView = nullptr;
        }

        HRESULT hr = oResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);

        // Recreate render target view
        ID3D11Texture2D* pBackBuffer = nullptr;
        pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBackBuffer);
        if (pBackBuffer) {
            g_pDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_pRenderTargetView);
            pBackBuffer->Release();
        }

        return hr;
    }

    // Get swapchain via dummy device
    IDXGISwapChain* GetSwapChain() {
        // Create dummy window
        WNDCLASSEXA wc = { sizeof(WNDCLASSEXA), CS_CLASSDC, DefWindowProcA, 0, 0, GetModuleHandleA(nullptr), nullptr, nullptr, nullptr, nullptr, "DummyClass", nullptr };
        RegisterClassExA(&wc);
        HWND hWnd = CreateWindowA("DummyClass", "", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

        DXGI_SWAP_CHAIN_DESC sd = {};
        sd.BufferCount = 1;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hWnd;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        ID3D11Device* pDevice = nullptr;
        ID3D11DeviceContext* pContext = nullptr;
        IDXGISwapChain* pSwapChain = nullptr;

        D3D_FEATURE_LEVEL featureLevel;
        D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &pSwapChain, &pDevice, &featureLevel, &pContext);

        // Get vtable
        void** pVTable = *(void***)pSwapChain;

        // Store pointers for hooking
        static void* presentAddr = pVTable[8];
        static void* resizeBuffersAddr = pVTable[13];

        // Cleanup dummy objects
        pContext->Release();
        pDevice->Release();
        pSwapChain->Release();
        DestroyWindow(hWnd);
        UnregisterClassA("DummyClass", wc.hInstance);

        // Return vtable addresses via static
        return (IDXGISwapChain*)presentAddr; // Abuse return to pass present address
    }

    void Initialize() {
        // Get Present address
        WNDCLASSEXA wc = { sizeof(WNDCLASSEXA), CS_CLASSDC, DefWindowProcA, 0, 0, GetModuleHandleA(nullptr), nullptr, nullptr, nullptr, nullptr, "DX11Hook", nullptr };
        RegisterClassExA(&wc);
        HWND hWnd = CreateWindowA("DX11Hook", "", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

        DXGI_SWAP_CHAIN_DESC sd = {};
        sd.BufferCount = 1;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hWnd;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        ID3D11Device* pDevice = nullptr;
        ID3D11DeviceContext* pContext = nullptr;
        IDXGISwapChain* pSwapChain = nullptr;
        D3D_FEATURE_LEVEL featureLevel;

        if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &pSwapChain, &pDevice, &featureLevel, &pContext))) {
            DestroyWindow(hWnd);
            UnregisterClassA("DX11Hook", wc.hInstance);
            return;
        }

        // Get vtable
        void** pVTable = *(void***)pSwapChain;
        void* pPresent = pVTable[8];
        void* pResizeBuffers = pVTable[13];

        // Cleanup
        pContext->Release();
        pDevice->Release();
        pSwapChain->Release();
        DestroyWindow(hWnd);
        UnregisterClassA("DX11Hook", wc.hInstance);

        // Initialize MinHook
        MH_Initialize();

        // Hook Present
        MH_CreateHook(pPresent, &hkPresent, (void**)&oPresent);
        MH_EnableHook(pPresent);

        // Hook ResizeBuffers
        MH_CreateHook(pResizeBuffers, &hkResizeBuffers, (void**)&oResizeBuffers);
        MH_EnableHook(pResizeBuffers);

        // Start feature threads
        g_bRunning = true;
        g_hAimbotThread = CreateThread(nullptr, 0, AimbotThread, nullptr, 0, nullptr);
        g_hTriggerbotThread = CreateThread(nullptr, 0, TriggerbotThread, nullptr, 0, nullptr);
        
        printf("[+] Feature threads started\n");
    }

    void Shutdown() {
        // Stop feature threads
        g_bRunning = false;
        
        if (g_hAimbotThread) {
            WaitForSingleObject(g_hAimbotThread, 1000);
            CloseHandle(g_hAimbotThread);
            g_hAimbotThread = nullptr;
        }
        if (g_hTriggerbotThread) {
            WaitForSingleObject(g_hTriggerbotThread, 1000);
            CloseHandle(g_hTriggerbotThread);
            g_hTriggerbotThread = nullptr;
        }
        
        printf("[+] Feature threads stopped\n");

        // Disable hooks
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();

        // Restore WndProc
        if (oWndProc) {
            SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)oWndProc);
        }

        // Shutdown ImGui
        if (g_bInitialized) {
            ImGui_ImplDX11_Shutdown();
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
        }

        // Release D3D objects
        if (g_pRenderTargetView) g_pRenderTargetView->Release();
        if (g_pContext) g_pContext->Release();
        if (g_pDevice) g_pDevice->Release();
    }

    void RenderMenu() {
        ImGui::SetNextWindowSize(ImVec2(350, 300), ImGuiCond_FirstUseEver);
        ImGui::Begin("CS2 Cheat", &g_bMenuOpen, ImGuiWindowFlags_NoCollapse);

        // ESP Section
        if (ImGui::CollapsingHeader("ESP", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("Enable ESP", &g_bEspEnabled);
            ImGui::Checkbox("Boxes", &g_bEspBoxes);
            ImGui::Checkbox("Health", &g_bEspHealth);
            ImGui::Checkbox("Names", &g_bEspNames);
            ImGui::Checkbox("FOV Circle", &g_bEspFovCircle);
        }

        // Aimbot Section
        if (ImGui::CollapsingHeader("Aimbot")) {
                ImGui::Checkbox("Aimbot Enabled", &g_bAimbotEnabled);
                ImGui::SliderFloat("Aimbot FOV", &g_fAimbotFov, 1.0f, 50.0f);
                ImGui::SliderFloat("Aimbot Smoothing", &g_fAimbotSmooth, 1.0f, 50.0f);
                ImGui::Checkbox("Aimbot Team Check", &g_bAimbotTeamCheck);
                ImGui::Checkbox("Aimbot RCS", &g_bAimbotRcs);
                
                const char* bones[] = { "Head", "Neck", "Chest" };
                static int boneIdx = 0;
                if (ImGui::Combo("Target Bone", &boneIdx, bones, IM_ARRAYSIZE(bones))) {
                    if (boneIdx == 0) g_nAimbotBone = 6;
                    else if (boneIdx == 1) g_nAimbotBone = 5;
                    else if (boneIdx == 2) g_nAimbotBone = 4;
                }
        }

        // Triggerbot Section
        if (ImGui::CollapsingHeader("Triggerbot")) {
            ImGui::Checkbox("Enable Triggerbot", &g_bTriggerbotEnabled);
        }

        ImGui::Separator();
        ImGui::Text("Press INSERT to toggle menu");
        ImGui::Text("Press END to unload");

        ImGui::End();
    }

    void RenderESP() {
        // Get game modules and offsets
        uintptr_t clientBase = (uintptr_t)GetModuleHandleA("client.dll");
        if (!clientBase) return;

        // Get entity list
        uintptr_t entityList = *(uintptr_t*)(clientBase + cs2_dumper::offsets::client_dll::dwEntityList);
        if (!entityList) return;

        // Get local player pawn
        uintptr_t localPawn = *(uintptr_t*)(clientBase + cs2_dumper::offsets::client_dll::dwLocalPlayerPawn);
        if (!localPawn) return;

        // Get local team
        int localTeam = *(uint8_t*)(localPawn + 0x3F3); // m_iTeamNum

        // Get view matrix
        view_matrix_t viewMatrix;
        memcpy(&viewMatrix, (void*)(clientBase + 0x230CC90), sizeof(view_matrix_t)); // dwViewMatrix

        // Get screen size
        ImGuiIO& io = ImGui::GetIO();
        int screenWidth = (int)io.DisplaySize.x;
        int screenHeight = (int)io.DisplaySize.y;

        // Get background draw list
        ImDrawList* drawList = ImGui::GetBackgroundDrawList();

        // Iterate entities
        for (int i = 1; i <= 64; i++) {
            // Get list entry
            uintptr_t listEntry = *(uintptr_t*)(entityList + 0x10 + 8 * (i >> 9));
            if (!listEntry) continue;

            // Get controller (STRIDE IS 0x70!)
            uintptr_t controller = *(uintptr_t*)(listEntry + 0x70 * (i & 0x1FF));
            if (!controller) continue;

            // Get pawn handle
            uint32_t pawnHandle = *(uint32_t*)(controller + 0x6C4); // m_hPawn
            if (!pawnHandle) continue;

            // Get pawn entry
            uintptr_t pawnEntry = *(uintptr_t*)(entityList + 0x10 + 8 * ((pawnHandle & 0x7FFF) >> 9));
            if (!pawnEntry) continue;

            // Get pawn
            uintptr_t pawn = *(uintptr_t*)(pawnEntry + 0x70 * (pawnHandle & 0x1FF));
            if (!pawn || pawn == localPawn) continue;

            // Read pawn data
            int health = *(int*)(pawn + 0x354); // m_iHealth
            int team = *(uint8_t*)(pawn + 0x3F3); // m_iTeamNum
            uint8_t lifeState = *(uint8_t*)(pawn + 0x35C); // m_lifeState

            // Skip dead players
            if (health <= 0 || lifeState != 0) continue;

            // Get game scene node for position
            uintptr_t gameSceneNode = *(uintptr_t*)(pawn + 0x338); // m_pGameSceneNode
            if (!gameSceneNode) continue;

            // Get origin (vec origin is at offset 0xD0 in CGameSceneNode)
            Vector3 origin = *(Vector3*)(gameSceneNode + 0xD0);

            // World to screen
            Vector2 screenPos;
            Vector2 headScreenPos;
            Vector3 headPos = origin;
            headPos.z += 72.0f; // Approximate head height

            if (!WorldToScreen(origin, screenPos, viewMatrix, screenWidth, screenHeight)) continue;
            if (!WorldToScreen(headPos, headScreenPos, viewMatrix, screenWidth, screenHeight)) continue;

            // Calculate box dimensions
            float boxHeight = screenPos.y - headScreenPos.y;
            float boxWidth = boxHeight * 0.5f;

            // Team color
            ImU32 color = (team == 2) ? IM_COL32(255, 100, 100, 255) : IM_COL32(100, 100, 255, 255); // T=red, CT=blue

            // Draw box
            if (g_bEspBoxes) {
                drawList->AddRect(
                    ImVec2(headScreenPos.x - boxWidth / 2, headScreenPos.y),
                    ImVec2(headScreenPos.x + boxWidth / 2, screenPos.y),
                    color, 0.0f, 0, 2.0f
                );
            }

            // Draw health bar
            if (g_bEspHealth) {
                float healthPercent = health / 100.0f;
                ImU32 healthColor = IM_COL32(255 * (1 - healthPercent), 255 * healthPercent, 0, 255);
                
                drawList->AddRectFilled(
                    ImVec2(headScreenPos.x - boxWidth / 2 - 6, screenPos.y),
                    ImVec2(headScreenPos.x - boxWidth / 2 - 2, screenPos.y - boxHeight * healthPercent),
                    healthColor
                );
                drawList->AddRect(
                    ImVec2(headScreenPos.x - boxWidth / 2 - 6, headScreenPos.y),
                    ImVec2(headScreenPos.x - boxWidth / 2 - 2, screenPos.y),
                    IM_COL32(0, 0, 0, 255)
                );
            }

            // Draw name
            if (g_bEspNames) {
                // Get player name from controller
                const char* name = (const char*)(controller + 0x6F8); // m_iszPlayerName
                if (name && name[0]) {
                    ImVec2 textSize = ImGui::CalcTextSize(name);
                    drawList->AddText(
                        ImVec2(headScreenPos.x - textSize.x / 2, headScreenPos.y - 15),
                        IM_COL32(255, 255, 255, 255),
                        name
                    );
                }
            }
        } // End of for loop

        // Draw FOV circle
        if (g_bEspFovCircle && g_bAimbotEnabled) {
            drawList->AddCircle(
                ImVec2(screenWidth / 2.0f, screenHeight / 2.0f),
                g_fAimbotFov * 10.0f,
                IM_COL32(255, 255, 255, 100),
                64, 1.5f
            );
        }
    } // End of RenderESP function


    Vector3 GetBonePosition(uintptr_t pawn, int boneId) {
        uintptr_t gameSceneNode = *(uintptr_t*)(pawn + 0x338); // m_pGameSceneNode
        if (!gameSceneNode) return { 0, 0, 0 };
        
        uintptr_t boneArray = *(uintptr_t*)(gameSceneNode + 0x1E0); // dwBoneMatrix
        if (!boneArray) boneArray = *(uintptr_t*)(gameSceneNode + 0x1F0); // Try fallback
        if (!boneArray) return { 0, 0, 0 };
        
        return *(Vector3*)(boneArray + boneId * 32);
    }

    static uintptr_t g_lockedPawn = 0;

    void RunAimbot() {
        if (!(GetAsyncKeyState(VK_RBUTTON) & 0x8000)) {
            g_lockedPawn = 0;
            return;
        }

        uintptr_t clientBase = (uintptr_t)GetModuleHandleA("client.dll");
        if (!clientBase) return;

        uintptr_t entityList = *(uintptr_t*)(clientBase + 0x24ABF98);
        if (!entityList) return;

        uintptr_t localPawn = *(uintptr_t*)(clientBase + 0x2066AE0);
        if (!localPawn) return;

        uintptr_t localSceneNode = *(uintptr_t*)(localPawn + 0x338);
        if (!localSceneNode) return;
        
        Vector3 localOrigin = *(Vector3*)(localSceneNode + 0xD0);
        Vector3 viewOffset = *(Vector3*)(localPawn + 0xD58);
        if (viewOffset.z < 10.0f) viewOffset.z = 64.0f;
        
        Vector3 eyePos = localOrigin + viewOffset;
        
        static DWORD lastAimLog = 0;
        bool logThisFrame = (GetTickCount() - lastAimLog > 1000);

        if (logThisFrame) {
            printf("[Aimbot] EyeZ: %.1f (OriginZ: %.1f, ViewOffZ: %.1f)\n", 
                eyePos.z, localOrigin.z, viewOffset.z);
        }

        QAngle currentAngles = *(QAngle*)(clientBase + 0x2317708);
        Vector3 aimPunch = *(Vector3*)(localPawn + 0x16CC);
        int localTeam = *(uint8_t*)(localPawn + 0x3F3);

        view_matrix_t viewMatrix;
        memcpy(&viewMatrix, (void*)(clientBase + 0x230CC90), sizeof(view_matrix_t));

        ImGuiIO& io = ImGui::GetIO();
        int screenWidth = (int)io.DisplaySize.x;
        int screenHeight = (int)io.DisplaySize.y;
        Vector2 screenCenter(screenWidth / 2.0f, screenHeight / 2.0f);

        float bestDist = g_fAimbotFov * 10.0f;
        QAngle bestTargetAngle;
        bool foundTarget = false;
        
        uintptr_t firstValidPawn = 0;
        Vector3 firstValidTargetPos;
        Vector2 firstValidScreenPos;
        float firstValidDist = 0;
        
        int validCount = 0;
        int boneFoundCount = 0;

        // Sticky Target check: prioritized if still valid
        if (g_lockedPawn) {
            int hp = *(int*)(g_lockedPawn + 0x354);
            int team = *(uint8_t*)(g_lockedPawn + 0x3F3);
            if (hp > 0 && (localTeam != team || !g_bAimbotTeamCheck)) {
                Vector3 targetPos = GetBonePosition(g_lockedPawn, g_nAimbotBone);
                if (targetPos.x != 0.0f || targetPos.y != 0.0f) {
                    Vector2 screenPos;
                    if (WorldToScreen(targetPos, screenPos, viewMatrix, screenWidth, screenHeight)) {
                        float dist = sqrtf(powf(screenPos.x - screenCenter.x, 2) + powf(screenPos.y - screenCenter.y, 2));
                        if (dist < bestDist * 1.5f) { // Sticky leash is 1.5x FOV
                            bestDist = dist;
                            bestTargetAngle = Vector3::CalculateAngle(eyePos, targetPos);
                            foundTarget = true;
                            // Reset loop if we stay locked
                        } else {
                            g_lockedPawn = 0;
                        }
                    } else {
                        g_lockedPawn = 0;
                    }
                } else {
                    g_lockedPawn = 0;
                }
            } else {
                g_lockedPawn = 0;
            }
        }

        if (!foundTarget) {
            for (int i = 0; i < 64; i++) {
                uintptr_t listEntry = *(uintptr_t*)(entityList + 0x10 + 8 * (i >> 9));
                if (!listEntry) continue;

                uintptr_t controller = *(uintptr_t*)(listEntry + 0x70 * (i & 0x1FF));
                if (!controller) continue;

                uint32_t pawnHandle = *(uint32_t*)(controller + 0x6C4);
                if (!pawnHandle) continue;

                uintptr_t pawnEntry = *(uintptr_t*)(entityList + 0x10 + 8 * ((pawnHandle & 0x7FFF) >> 9));
                if (!pawnEntry) continue;

                uintptr_t pawn = *(uintptr_t*)(pawnEntry + 0x70 * (pawnHandle & 0x1FF));
                if (!pawn || pawn == localPawn) continue;

                int health = *(int*)(pawn + 0x354);
                uint8_t lifeState = *(uint8_t*)(pawn + 0x35C);
                if (health <= 0 || lifeState != 0) continue;
                
                validCount++;

                uintptr_t gameSceneNode = *(uintptr_t*)(pawn + 0x338);
                uintptr_t boneArray = 0;
                if (gameSceneNode) {
                    boneArray = *(uintptr_t*)(gameSceneNode + 0x1E0);
                    if (!boneArray) boneArray = *(uintptr_t*)(gameSceneNode + 0x1F0);
                }

                if (boneArray) boneFoundCount++;

                if (g_bAimbotTeamCheck) {
                    int enemyTeamNum = *(uint8_t*)(pawn + 0x3F3);
                    if (localTeam == enemyTeamNum) continue;
                }

                if (!boneArray) continue;

                Vector3 targetPos = GetBonePosition(pawn, g_nAimbotBone);
                if (targetPos.x == 0.0f && targetPos.y == 0.0f) continue;

                Vector2 targetScreen;
                bool onScreen = WorldToScreen(targetPos, targetScreen, viewMatrix, screenWidth, screenHeight);
                float dist = sqrtf(powf(targetScreen.x - screenCenter.x, 2) + powf(targetScreen.y - screenCenter.y, 2));

                if (firstValidPawn == 0) {
                    firstValidPawn = pawn;
                    firstValidTargetPos = targetPos;
                    firstValidScreenPos = targetScreen;
                    firstValidDist = dist;
                }

                if (dist < bestDist) {
                    bestDist = dist;
                    bestTargetAngle = Vector3::CalculateAngle(eyePos, targetPos);
                    foundTarget = true;
                    g_lockedPawn = pawn;
                }
            }
        }

        if (logThisFrame) {
            if (boneFoundCount > 0) {
                printf("[Debug] Target #1: Pawn: %p, WPos: %.1f %.1f %.1f, SPos: %.1f %.1f, Dist: %.1f, Found: %d\n", 
                    (void*)firstValidPawn, firstValidTargetPos.x, firstValidTargetPos.y, firstValidTargetPos.z, 
                    firstValidScreenPos.x, firstValidScreenPos.y, firstValidDist, foundTarget);
                if (foundTarget) {
                    printf("[Debug] Target Angle: %.2f, %.2f | Cur Angle: %.2f, %.2f | Locked: %s\n", 
                        bestTargetAngle.x, bestTargetAngle.y, currentAngles.x, currentAngles.y, 
                        g_lockedPawn ? "YES" : "NO");
                }
            }
            lastAimLog = GetTickCount();
        }

        if (foundTarget) {
            if (g_bAimbotRcs) {
                bestTargetAngle.x -= aimPunch.x * 2.0f;
                bestTargetAngle.y -= aimPunch.y * 2.0f;
            }

            bestTargetAngle.Clamp();

            if (g_fAimbotSmooth > 1.0f) {
                QAngle delta = bestTargetAngle - currentAngles;
                delta.Clamp();
                currentAngles.x += delta.x / g_fAimbotSmooth;
                currentAngles.y += delta.y / g_fAimbotSmooth;
            } else {
                currentAngles = bestTargetAngle;
            }

            currentAngles.Clamp();
            *(QAngle*)(clientBase + 0x2317708) = currentAngles;
        }
    }


    // Static variables for triggerbot state and debug timing
    static DWORD lastTriggerbotLog = 0;
    static int lastCrosshairId = -1;

    void RunTriggerbot() {
        uintptr_t clientBase = (uintptr_t)GetModuleHandleA("client.dll");
        if (!clientBase) return;

        uintptr_t localPawn = *(uintptr_t*)(clientBase + cs2_dumper::offsets::client_dll::dwLocalPlayerPawn);
        if (!localPawn) return;

        // Get crosshair entity ID (m_iIDEntIndex in C_CSPlayerPawnBase)
        // offset 0x3EAC provided by user
        int crosshairId = *(int*)(localPawn + 0x3EAC);
        
        // Debug log every 500ms to avoid spam
        DWORD now = GetTickCount();
        if (now - lastTriggerbotLog > 500 || crosshairId != lastCrosshairId) {
            if (crosshairId > 0) {
                printf("[Triggerbot] CrosshairID: %d\n", crosshairId);
            }
            lastTriggerbotLog = now;
            lastCrosshairId = crosshairId;
        }

        // Entity IDs can be much higher than 64 in CS2!
        // Only filter out invalid (0 or negative)
        if (crosshairId <= 0) return;

        // Get entity at crosshair using the full entity handle
        uintptr_t entityList = *(uintptr_t*)(clientBase + cs2_dumper::offsets::client_dll::dwEntityList);
        if (!entityList) {
            printf("[Triggerbot] Entity list is null\n");
            return;
        }

        // Use correct entity lookup with crosshairId (mask with 0x7FFF for safety)
        int entityIndex = crosshairId & 0x7FFF;
        uintptr_t listEntry = *(uintptr_t*)(entityList + 0x10 + 8 * (entityIndex >> 9));
        if (!listEntry) {
            printf("[Triggerbot] List entry is null for ID %d (index %d)\n", crosshairId, entityIndex);
            return;
        }

        uintptr_t entity = *(uintptr_t*)(listEntry + 0x70 * (entityIndex & 0x1FF));
        if (!entity) {
            printf("[Triggerbot] Entity is null for ID %d (index %d)\n", crosshairId, entityIndex);
            return;
        }

        // Check entity health
        int entityHealth = *(int*)(entity + 0x354);
        if (entityHealth <= 0) {
            return; // Dead entity
        }

        // Check if enemy
        int localTeam = *(uint8_t*)(localPawn + 0x3F3);
        int entityTeam = *(uint8_t*)(entity + 0x3F3);

        printf("[Triggerbot] Entity HP: %d, LocalTeam: %d, EntityTeam: %d\n", entityHealth, localTeam, entityTeam);

        // Team check removed - shoot anyone at crosshair
        if (entityTeam != 0) {
            printf("[Triggerbot] SHOOTING at target!\n");
            
            // Use SendInput for reliable input simulation
            INPUT inputs[2] = {};
            
            // Mouse down
            inputs[0].type = INPUT_MOUSE;
            inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
            
            // Mouse up
            inputs[1].type = INPUT_MOUSE;
            inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            
            // Send mouse down
            SendInput(1, &inputs[0], sizeof(INPUT));
            Sleep(30);
            // Send mouse up
            SendInput(1, &inputs[1], sizeof(INPUT));
        }
    }

    // Aimbot thread - runs independently from render loop
    DWORD WINAPI AimbotThread(LPVOID lpParam) {
        printf("[+] Aimbot thread started\n");
        
        while (g_bRunning) {
            if (g_bAimbotEnabled) {
                RunAimbot();
            }
            Sleep(1); // ~1000Hz polling rate
        }
        
        printf("[+] Aimbot thread exiting\n");
        return 0;
    }

    // Triggerbot thread - runs independently from render loop
    DWORD WINAPI TriggerbotThread(LPVOID lpParam) {
        printf("[+] Triggerbot thread started\n");
        
        while (g_bRunning) {
            if (g_bTriggerbotEnabled) {
                RunTriggerbot();
            }
            Sleep(5); // ~200Hz polling rate (enough for triggerbot)
        }
        
        printf("[+] Triggerbot thread exiting\n");
        return 0;
    }
}

