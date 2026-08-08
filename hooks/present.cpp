// hooks/present.cpp
#include "pch.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// Safe memory read - returns false on bad address
template<typename T>
static bool SafeRead(uintptr_t addr, T& out) {
    __try {
        if (!addr) return false;
        out = *(T*)addr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

namespace Hooks {

    // --- Types ---
    typedef HRESULT(__stdcall* Present_t)(IDXGISwapChain*, UINT, UINT);
    typedef HRESULT(__stdcall* ResizeBuffers_t)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
    typedef LRESULT(__stdcall* WndProc_t)(HWND, UINT, WPARAM, LPARAM);

    // --- Hooks ---
    Present_t       oPresent       = nullptr;
    ResizeBuffers_t oResizeBuffers = nullptr;
    WndProc_t       oWndProc       = nullptr;

    // --- D3D11 ---
    ID3D11Device*            g_pDevice          = nullptr;
    ID3D11DeviceContext*     g_pContext         = nullptr;
    ID3D11RenderTargetView*  g_pRTV             = nullptr;
    HWND                     g_hWnd             = nullptr;
    bool                     g_bInit            = false;

    // --- Module offsets (2026-08-07 dump) ---
    constexpr uintptr_t OFF_ENTITY_LIST       = 0x254FE80;
    constexpr uintptr_t OFF_LOCAL_PAWN        = 0x23A5238;
    constexpr uintptr_t OFF_VIEW_MATRIX       = 0x23AA340;
    constexpr uintptr_t OFF_VIEW_ANGLES       = 0x23BAE18;

    // --- Schema offsets (hardcoded from dump, stable across CS2 updates) ---
    constexpr uintptr_t H_HEALTH       = 0x34C;  // C_BaseEntity::m_iHealth
    constexpr uintptr_t H_TEAMNUM      = 0x3E7;  // C_BaseEntity::m_iTeamNum
    constexpr uintptr_t H_LIFESTATE    = 0x354;  // C_BaseEntity::m_lifeState
    constexpr uintptr_t H_GAMESCENE    = 0x330;  // C_BaseEntity::m_pGameSceneNode
    constexpr uintptr_t H_ABSORIGIN    = 0xC8;   // CGameSceneNode::m_vecAbsOrigin
    constexpr uintptr_t H_HPLAYERPAWN  = 0x914;  // CCSPlayerController::m_hPlayerPawn
    constexpr uintptr_t H_HPAWN        = 0x6BC;  // CBasePlayerController::m_hPawn
    constexpr uintptr_t H_PLAYERNAME   = 0x6F4;  // CBasePlayerController::m_iszPlayerName
    constexpr uintptr_t H_VIEWOFFSET   = 0xE78;  // C_BaseModelEntity::m_vecViewOffset
    constexpr uintptr_t H_AIMPUNCH_SVC = 0x14B8; // C_CSPlayerPawn::m_pAimPunchServices (ptr)
    constexpr uintptr_t H_AIMPUNCH     = 0x50;   // CCSPlayer_AimPunchServices::m_predictableBaseAngle
    constexpr uintptr_t H_CROSSHAIRID  = 0x342C; // C_CSPlayerPawn::m_iIDEntIndex
    constexpr uintptr_t BONE_ARRAY_OFF = 0x140 + 0x80; // CSkeletonInstance::m_modelState + 0x80
    constexpr uintptr_t H_FLAGS        = 0x3F4;  // C_BaseEntity::m_fFlags
    constexpr uint32_t  FL_ONGROUND    = 1 << 0;

    // --- Feature toggles ---
    bool g_espEnabled    = true;
    bool g_espBoxes      = true;
    bool g_espHealth     = true;
    bool g_espNames      = true;
    bool g_espTeamCheck  = true;
    bool g_espSkeleton   = true;
    bool g_espHeadDot    = true;
    bool g_aimbotEnabled = false;
    float g_aimbotFov    = 5.0f;
    float g_aimbotSmooth = 5.0f;
    bool g_aimbotTeam    = true;
    int  g_aimbotBone    = 6; // head
    bool g_trigEnabled   = false;
    bool g_bhopEnabled   = false;

    // --- State ---
    bool           g_bRunning       = true;
    bool           g_bMenuOpen      = true;
    int            g_screenW        = 1920;
    int            g_screenH        = 1080;
    HANDLE         g_hAimbotThread  = nullptr;
    HANDLE         g_hTrigThread    = nullptr;
    HANDLE         g_hBhopThread    = nullptr;
    uintptr_t      g_stride         = 0; // auto-detected entity stride

    // --- Forward declarations ---
    void RenderMenu();
    void RenderESP();
    void RunAimbot();
    void RunTriggerbot();
    void RunBhop();
    DWORD WINAPI AimbotThread(LPVOID);
    DWORD WINAPI TrigThread(LPVOID);
    DWORD WINAPI BhopThread(LPVOID);

    // =========================================================
    // Entity helpers
    // =========================================================

    uintptr_t GetEntity(uintptr_t list, int idx, uintptr_t stride) {
        uintptr_t chunk = 0;
        if (!SafeRead<uintptr_t>(list + 0x10 + 8 * ((idx & 0x7FFF) >> 9), chunk) || !chunk) return 0;
        uintptr_t ent = 0;
        SafeRead<uintptr_t>(chunk + stride * (idx & 0x1FF), ent);
        return ent;
    }

    uintptr_t GetPawn(uintptr_t list, uintptr_t ctrl, uintptr_t stride) {
        uint32_t h = 0;
        if (SafeRead<uint32_t>(ctrl + H_HPLAYERPAWN, h) && h) {
            uintptr_t p = GetEntity(list, h & 0x7FFF, stride);
            if (p) return p;
        }
        h = 0;
        if (SafeRead<uint32_t>(ctrl + H_HPAWN, h) && h)
            return GetEntity(list, h & 0x7FFF, stride);
        return 0;
    }

    void DrawSkeleton(ImDrawList* dl, uintptr_t pawn, const view_matrix_t& vm, int sw, int sh, ImU32 col) {
        uintptr_t gsn = 0; SafeRead<uintptr_t>(pawn + H_GAMESCENE, gsn); if (!gsn) return;
        uintptr_t ba  = 0; SafeRead<uintptr_t>(gsn + BONE_ARRAY_OFF, ba); if (!ba) return;

        // CS2 bone pairs: {from, to}
        static const int pairs[][2] = {
            {6,5},{5,4},{4,3},{3,2},{2,1},          // spine + neck
            {4,8},{8,9},{9,10},{10,11},              // left arm
            {4,13},{13,14},{14,15},{15,16},          // right arm
            {1,22},{22,23},{23,24},                  // left leg
            {1,25},{25,26},{26,27}                   // right leg
        };

        for (auto& p : pairs) {
            Vector3 w0{}, w1{};
            SafeRead<Vector3>(ba + p[0] * 32, w0);
            SafeRead<Vector3>(ba + p[1] * 32, w1);
            if ((w0.x == 0 && w0.y == 0) || (w1.x == 0 && w1.y == 0)) continue;
            Vector2 s0{}, s1{};
            if (WorldToScreen(w0, s0, vm, sw, sh) && WorldToScreen(w1, s1, vm, sw, sh))
                dl->AddLine(ImVec2(s0.x, s0.y), ImVec2(s1.x, s1.y), col, 1.1f);
        }
    }

    Vector3 GetBonePos(uintptr_t pawn, int bone) {
        uintptr_t gsn = 0; SafeRead<uintptr_t>(pawn + H_GAMESCENE, gsn); if (!gsn) return {};
        uintptr_t ba  = 0; SafeRead<uintptr_t>(gsn + BONE_ARRAY_OFF, ba);
        if (ba) {
            Vector3 p{}; SafeRead<Vector3>(ba + bone * 32, p);
            if (p.x != 0 || p.y != 0) return p;
        }
        Vector3 o{}; SafeRead<Vector3>(gsn + H_ABSORIGIN, o); o.z += 72.f; return o;
    }

    // =========================================================
    // WndProc hook
    // =========================================================
    LRESULT CALLBACK hkWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_KEYDOWN && wParam == VK_INSERT) { g_bMenuOpen = !g_bMenuOpen; return 0; }
        if (g_bMenuOpen && ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return 0;
        return CallWindowProcA(oWndProc, hWnd, msg, wParam, lParam);
    }

    // =========================================================
    // Present hook
    // =========================================================
    HRESULT __stdcall hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
        if (!g_bInit) {
            if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&g_pDevice))) {
                g_pDevice->GetImmediateContext(&g_pContext);
                DXGI_SWAP_CHAIN_DESC desc; sc->GetDesc(&desc); g_hWnd = desc.OutputWindow;
                ID3D11Texture2D* bb = nullptr;
                sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
                if (bb) { g_pDevice->CreateRenderTargetView(bb, nullptr, &g_pRTV); bb->Release(); }
                oWndProc = (WndProc_t)SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);
                ImGui::CreateContext();
                ImGui::StyleColorsDark();
                ImGui_ImplWin32_Init(g_hWnd);
                ImGui_ImplDX11_Init(g_pDevice, g_pContext);
                g_bInit = true;
            }
        }

        if (g_bInit) {
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            ImGuiIO& io = ImGui::GetIO();
            g_screenW = (int)io.DisplaySize.x;
            g_screenH = (int)io.DisplaySize.y;

            if (g_bMenuOpen)  RenderMenu();
            if (g_espEnabled) RenderESP();

            ImGui::Render();
            g_pContext->OMSetRenderTargets(1, &g_pRTV, nullptr);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        }

        return oPresent(sc, sync, flags);
    }

    // =========================================================
    // ResizeBuffers hook
    // =========================================================
    HRESULT __stdcall hkResizeBuffers(IDXGISwapChain* sc, UINT bc, UINT w, UINT h, DXGI_FORMAT fmt, UINT scf) {
        if (g_pRTV) { g_pRTV->Release(); g_pRTV = nullptr; }
        HRESULT hr = oResizeBuffers(sc, bc, w, h, fmt, scf);
        ID3D11Texture2D* bb = nullptr;
        sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
        if (bb) { g_pDevice->CreateRenderTargetView(bb, nullptr, &g_pRTV); bb->Release(); }
        return hr;
    }

    // =========================================================
    // Menu
    // =========================================================
    void RenderMenu() {
        ImGui::SetNextWindowSize(ImVec2(320, 280), ImGuiCond_FirstUseEver);
        ImGui::Begin("CS2 Cheat", &g_bMenuOpen, ImGuiWindowFlags_NoCollapse);

        if (ImGui::CollapsingHeader("ESP", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("Enable ESP",    &g_espEnabled);
            ImGui::Checkbox("Boxes",         &g_espBoxes);
            ImGui::Checkbox("Skeleton",      &g_espSkeleton);
            ImGui::Checkbox("Head Dot",      &g_espHeadDot);
            ImGui::Checkbox("Health",        &g_espHealth);
            ImGui::Checkbox("Names",         &g_espNames);
            ImGui::Checkbox("Team Check",    &g_espTeamCheck);
        }
        if (ImGui::CollapsingHeader("Aimbot")) {
            ImGui::Checkbox("Enable (hold RMB)", &g_aimbotEnabled);
            ImGui::SliderFloat("FOV",      &g_aimbotFov,    1.f, 40.f);
            ImGui::SliderFloat("Smooth",   &g_aimbotSmooth, 1.f, 20.f);
            ImGui::Checkbox("Team Check",  &g_aimbotTeam);
            const char* bones[] = { "Head", "Neck", "Chest" };
            static int bi = 0;
            if (ImGui::Combo("Bone", &bi, bones, 3)) {
                g_aimbotBone = (bi == 0) ? 6 : (bi == 1) ? 5 : 4;
            }
        }
        if (ImGui::CollapsingHeader("Triggerbot")) {
            ImGui::Checkbox("Enable Triggerbot", &g_trigEnabled);
        }
        if (ImGui::CollapsingHeader("Movement")) {
            ImGui::Checkbox("Auto Bhop (hold SPACE)", &g_bhopEnabled);
        }

        ImGui::Separator();
        ImGui::TextDisabled("INSERT = toggle menu");
        ImGui::TextDisabled("Stride: 0x%X", (unsigned)g_stride);
        ImGui::End();
    }

    // =========================================================
    // ESP
    // =========================================================
    void RenderESP() {
        uintptr_t client = (uintptr_t)GetModuleHandleA("client.dll");
        if (!client) return;

        uintptr_t elist = 0; SafeRead<uintptr_t>(client + OFF_ENTITY_LIST, elist); if (!elist) return;
        uintptr_t lpawn = 0; SafeRead<uintptr_t>(client + OFF_LOCAL_PAWN,  lpawn); if (!lpawn) return;

        // Stride auto-detection (re-runs every frame until valid players found)
        if (!g_stride) {
            for (uintptr_t s : {(uintptr_t)0x78, (uintptr_t)0x70, (uintptr_t)0x80}) {
                for (int i = 1; i <= 64; i++) {
                    uintptr_t ctrl = GetEntity(elist, i, s); if (!ctrl) continue;
                    uintptr_t pw   = GetPawn(elist, ctrl, s); if (!pw || pw == lpawn) continue; // skip self, must resolve another player
                    int hp = 0; SafeRead<int>(pw + H_HEALTH, hp);
                    if (hp > 0 && hp <= 100) { g_stride = s; break; }
                }
                if (g_stride) break;
            }
            if (!g_stride) return; // no other players yet, try next frame
        }

        ImGuiIO& io  = ImGui::GetIO();
        int sw = (int)io.DisplaySize.x, sh = (int)io.DisplaySize.y;
        if (sw < 10 || sh < 10) return;

        view_matrix_t vm; memcpy(&vm, (void*)(client + OFF_VIEW_MATRIX), sizeof(vm));
        ImDrawList* dl = ImGui::GetBackgroundDrawList();

        uint8_t localTeam = 0;
        SafeRead<uint8_t>(lpawn + H_TEAMNUM, localTeam);

        int drawn = 0;
        for (int i = 1; i <= 64; i++) {
            uintptr_t ctrl = GetEntity(elist, i, g_stride); if (!ctrl) continue;
            uintptr_t pawn = GetPawn(elist, ctrl, g_stride); if (!pawn || pawn == lpawn) continue;

            int hp = 0; SafeRead<int>(pawn + H_HEALTH, hp); if (hp <= 0 || hp > 100) continue;
            uint8_t ls = 1; SafeRead<uint8_t>(pawn + H_LIFESTATE, ls); if (ls != 0) continue;

            uint8_t team = 0; SafeRead<uint8_t>(pawn + H_TEAMNUM, team);
            if (g_espTeamCheck && team == localTeam) continue;

            uintptr_t gsn = 0; SafeRead<uintptr_t>(pawn + H_GAMESCENE, gsn); if (!gsn) continue;
            Vector3 origin{}; SafeRead<Vector3>(gsn + H_ABSORIGIN, origin);
            if (origin.x == 0 && origin.y == 0) continue;

            Vector3 head = origin;
            uintptr_t ba = 0; SafeRead<uintptr_t>(gsn + BONE_ARRAY_OFF, ba);
            if (ba) { Vector3 b{}; SafeRead<Vector3>(ba + 6*32, b); if (b.x||b.y) head = b; else head.z += 72.f; }
            else     { head.z += 72.f; }

            Vector2 foot2d, head2d;
            if (!WorldToScreen(origin, foot2d, vm, sw, sh)) continue;
            if (!WorldToScreen(head,   head2d, vm, sw, sh)) continue;

            float bh = foot2d.y - head2d.y; if (bh < 4.f) continue;
            float bw = bh * 0.45f;
            ImU32 col = (team == 2) ? IM_COL32(255,80,80,255) : IM_COL32(80,130,255,255);

            if (g_espBoxes)
                dl->AddRect(ImVec2(head2d.x-bw/2,head2d.y), ImVec2(head2d.x+bw/2,foot2d.y), col, 0,0,1.5f);

            if (g_espSkeleton)
                DrawSkeleton(dl, pawn, vm, sw, sh, IM_COL32(255,255,255,180));

            if (g_espHeadDot)
                dl->AddCircleFilled(ImVec2(head2d.x, head2d.y), bw * 0.18f, col);

            if (g_espHealth) {
                float pct = hp / 100.f;
                ImU32 hcol = IM_COL32((int)(255*(1-pct)), (int)(255*pct), 0, 255);
                dl->AddRectFilled(ImVec2(head2d.x-bw/2-6, foot2d.y),
                                  ImVec2(head2d.x-bw/2-2, foot2d.y - bh*pct), hcol);
            }

            if (g_espNames) {
                char name[128] = {};
                __try { memcpy(name, (void*)(ctrl + (uintptr_t)H_PLAYERNAME), 127); }
                __except(EXCEPTION_EXECUTE_HANDLER) {}
                if (name[0]) {
                    ImVec2 ts = ImGui::CalcTextSize(name);
                    dl->AddText(ImVec2(head2d.x - ts.x/2, head2d.y - 14), IM_COL32(255,255,255,255), name);
                }
            }
            drawn++;
        }

        // Reset stride if no players found so we re-detect next frame
        if (drawn == 0) g_stride = 0;

        // Debug line at bottom
        char dbg[64]; sprintf_s(dbg, "ESP stride:0x%X drawn:%d", (unsigned)g_stride, drawn);
        dl->AddText(ImVec2(10, (float)(sh-18)), IM_COL32(0,255,0,255), dbg);
    }

    // =========================================================
    // Aimbot (runs on separate thread, hold RMB)
    // =========================================================
    void RunAimbot() {
        if (!(GetAsyncKeyState(VK_RBUTTON) & 0x8000)) return;

        uintptr_t client = (uintptr_t)GetModuleHandleA("client.dll"); if (!client) return;
        uintptr_t elist  = 0; SafeRead<uintptr_t>(client + OFF_ENTITY_LIST, elist); if (!elist) return;
        uintptr_t lpawn  = 0; SafeRead<uintptr_t>(client + OFF_LOCAL_PAWN,  lpawn); if (!lpawn) return;
        if (!g_stride) return;

        // Current view angles
        QAngle viewAngles{};
        SafeRead<QAngle>(client + OFF_VIEW_ANGLES, viewAngles);
        if (viewAngles.x < -90 || viewAngles.x > 90) return; // garbage, skip

        // Local eye position
        uintptr_t gsn = 0; SafeRead<uintptr_t>(lpawn + H_GAMESCENE, gsn); if (!gsn) return;
        Vector3 origin{}; SafeRead<Vector3>(gsn + H_ABSORIGIN, origin);
        Vector3 voff{0,0,64.f}; SafeRead<Vector3>(lpawn + H_VIEWOFFSET, voff);
        if (voff.z < 10.f) voff.z = 64.f;
        Vector3 eyePos = origin + voff;

        uint8_t localTeam = 0; SafeRead<uint8_t>(lpawn + H_TEAMNUM, localTeam);

        view_matrix_t vm; memcpy(&vm, (void*)(client + OFF_VIEW_MATRIX), sizeof(vm));
        int sw = g_screenW, sh = g_screenH;
        if (sw <= 0 || sh <= 0) return;

        float bestDist = g_aimbotFov * 10.f;
        QAngle bestAngle{};
        bool found = false;

        for (int i = 1; i <= 64; i++) {
            uintptr_t ctrl = GetEntity(elist, i, g_stride); if (!ctrl) continue;
            uintptr_t pawn = GetPawn(elist, ctrl, g_stride); if (!pawn || pawn == lpawn) continue;

            int hp = 0; SafeRead<int>(pawn + H_HEALTH, hp); if (hp <= 0 || hp > 100) continue;
            uint8_t ls = 1; SafeRead<uint8_t>(pawn + H_LIFESTATE, ls); if (ls != 0) continue;
            if (g_aimbotTeam) {
                uint8_t t = 0; SafeRead<uint8_t>(pawn + H_TEAMNUM, t);
                if (t == localTeam) continue;
            }

            Vector3 targetPos = GetBonePos(pawn, g_aimbotBone);
            if (targetPos.x == 0 && targetPos.y == 0) continue;

            Vector2 scr{};
            if (!WorldToScreen(targetPos, scr, vm, sw, sh)) continue;

            float dx = scr.x - sw/2.f, dy = scr.y - sh/2.f;
            float dist = sqrtf(dx*dx + dy*dy);
            if (dist < bestDist) {
                bestDist = dist;
                bestAngle = Vector3::CalculateAngle(eyePos, targetPos);
                found = true;
            }
        }

        if (!found) return;

        // RCS
        Vector3 punch{};
        uintptr_t aimPunchSvc = 0;
        if (SafeRead<uintptr_t>(lpawn + H_AIMPUNCH_SVC, aimPunchSvc) && aimPunchSvc)
            SafeRead<Vector3>(aimPunchSvc + H_AIMPUNCH, punch);
        bestAngle.x -= punch.x * 2.f;
        bestAngle.y -= punch.y * 2.f;
        bestAngle.Clamp();

        // Smoothing
        if (g_aimbotSmooth > 1.f) {
            float dx = bestAngle.x - viewAngles.x;
            float dy = bestAngle.y - viewAngles.y;
            while (dy >  180.f) dy -= 360.f;
            while (dy < -180.f) dy += 360.f;
            bestAngle.x = viewAngles.x + dx / g_aimbotSmooth;
            bestAngle.y = viewAngles.y + dy / g_aimbotSmooth;
            bestAngle.Clamp();
        }

        *(QAngle*)(client + OFF_VIEW_ANGLES) = bestAngle;
    }

    // =========================================================
    // Triggerbot
    // =========================================================
    static bool g_trigFiring = false;

    void RunTriggerbot() {
        uintptr_t client = (uintptr_t)GetModuleHandleA("client.dll"); if (!client) return;
        uintptr_t lpawn  = 0; SafeRead<uintptr_t>(client + OFF_LOCAL_PAWN, lpawn); if (!lpawn) return;

        int xhairId = 0; SafeRead<int>(lpawn + H_CROSSHAIRID, xhairId);

        if (xhairId <= 0) {
            if (g_trigFiring) { *(int*)(client + cs2_dumper::buttons::attack) = 256; g_trigFiring = false; }
            return;
        }
        if (!g_stride) return;

        uintptr_t elist = 0; SafeRead<uintptr_t>(client + OFF_ENTITY_LIST, elist); if (!elist) return;
        uintptr_t target = GetEntity(elist, xhairId & 0x7FFF, g_stride); if (!target) {
            if (g_trigFiring) { *(int*)(client + cs2_dumper::buttons::attack) = 256; g_trigFiring = false; }
            return;
        }

        int hp = 0; SafeRead<int>(target + H_HEALTH, hp);
        uint8_t localTeam = 0, targetTeam = 0;
        SafeRead<uint8_t>(lpawn   + H_TEAMNUM, localTeam);
        SafeRead<uint8_t>(target  + H_TEAMNUM, targetTeam);

        if (hp > 0 && targetTeam != localTeam && targetTeam != 0) {
            if (!g_trigFiring) Sleep(12); // small reaction delay
            *(int*)(client + cs2_dumper::buttons::attack) = 65537;
            g_trigFiring = true;
        } else {
            if (g_trigFiring) { *(int*)(client + cs2_dumper::buttons::attack) = 256; g_trigFiring = false; }
        }
    }

    // =========================================================
    // Auto Bhop
    // =========================================================
    static bool g_bhopJumping = false;

    void RunBhop() {
        uintptr_t client = (uintptr_t)GetModuleHandleA("client.dll"); if (!client) return;

        if (!(GetAsyncKeyState(VK_SPACE) & 0x8000)) {
            if (g_bhopJumping) { *(int*)(client + cs2_dumper::buttons::jump) = 256; g_bhopJumping = false; }
            return;
        }

        uintptr_t lpawn = 0; SafeRead<uintptr_t>(client + OFF_LOCAL_PAWN, lpawn); if (!lpawn) return;

        uint32_t flags = 0; SafeRead<uint32_t>(lpawn + H_FLAGS, flags);
        if (flags & FL_ONGROUND) {
            *(int*)(client + cs2_dumper::buttons::jump) = 65537;
            g_bhopJumping = true;
        } else if (g_bhopJumping) {
            *(int*)(client + cs2_dumper::buttons::jump) = 256;
            g_bhopJumping = false;
        }
    }

    // =========================================================
    // Threads
    // =========================================================
    DWORD WINAPI AimbotThread(LPVOID) {
        while (g_bRunning) {
            if (g_aimbotEnabled) { __try { RunAimbot(); } __except(EXCEPTION_EXECUTE_HANDLER) {} }
            Sleep(1);
        }
        return 0;
    }

    DWORD WINAPI TrigThread(LPVOID) {
        while (g_bRunning) {
            if (g_trigEnabled) { __try { RunTriggerbot(); } __except(EXCEPTION_EXECUTE_HANDLER) {} }
            else if (g_trigFiring) {
                __try {
                    uintptr_t c = (uintptr_t)GetModuleHandleA("client.dll");
                    if (c) *(int*)(c + cs2_dumper::buttons::attack) = 256;
                } __except(EXCEPTION_EXECUTE_HANDLER) {}
                g_trigFiring = false;
            }
            Sleep(2);
        }
        return 0;
    }

    DWORD WINAPI BhopThread(LPVOID) {
        while (g_bRunning) {
            if (g_bhopEnabled) { __try { RunBhop(); } __except(EXCEPTION_EXECUTE_HANDLER) {} }
            Sleep(1);
        }
        return 0;
    }

    // =========================================================
    // Initialize / Shutdown
    // =========================================================
    void Initialize() {
        // Create dummy window/device just to get the vtable
        WNDCLASSEXA wc{ sizeof(wc), CS_CLASSDC, DefWindowProcA, 0,0, GetModuleHandleA(nullptr), 0,0,0,0,"DXHook",0 };
        RegisterClassExA(&wc);
        HWND hw = CreateWindowExA(0, "DXHook", "", WS_OVERLAPPEDWINDOW, 0,0,1,1, nullptr, nullptr, wc.hInstance, nullptr);

        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 1; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hw;
        sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
        IDXGISwapChain* swapchain = nullptr; D3D_FEATURE_LEVEL fl;

        if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &sd, &swapchain, &dev, &fl, &ctx))) {
            DestroyWindow(hw); UnregisterClassA("DXHook", wc.hInstance); return;
        }

        void** vtable     = *(void***)swapchain;
        void*  pPresent   = vtable[8];
        void*  pResizeBuf = vtable[13];

        ctx->Release(); dev->Release(); swapchain->Release();
        DestroyWindow(hw); UnregisterClassA("DXHook", wc.hInstance);

        MH_Initialize();
        MH_CreateHook(pPresent,   &hkPresent,       (void**)&oPresent);
        MH_EnableHook(pPresent);
        MH_CreateHook(pResizeBuf, &hkResizeBuffers, (void**)&oResizeBuffers);
        MH_EnableHook(pResizeBuf);

        g_bRunning = true;
        g_hAimbotThread = CreateThread(nullptr, 0, AimbotThread, nullptr, 0, nullptr);
        g_hTrigThread   = CreateThread(nullptr, 0, TrigThread,   nullptr, 0, nullptr);
        g_hBhopThread   = CreateThread(nullptr, 0, BhopThread,   nullptr, 0, nullptr);
    }

    void Shutdown() {
        g_bRunning = false;
        if (g_hAimbotThread) { WaitForSingleObject(g_hAimbotThread, 1000); CloseHandle(g_hAimbotThread); }
        if (g_hTrigThread)   { WaitForSingleObject(g_hTrigThread,   1000); CloseHandle(g_hTrigThread);   }
        if (g_hBhopThread)   { WaitForSingleObject(g_hBhopThread,   1000); CloseHandle(g_hBhopThread);   }
        MH_DisableHook(MH_ALL_HOOKS); MH_Uninitialize();
        if (oWndProc) SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)oWndProc);
        if (g_bInit) { ImGui_ImplDX11_Shutdown(); ImGui_ImplWin32_Shutdown(); ImGui::DestroyContext(); }
        if (g_pRTV)    g_pRTV->Release();
        if (g_pContext) g_pContext->Release();
        if (g_pDevice)  g_pDevice->Release();
    }

} // namespace Hooks
