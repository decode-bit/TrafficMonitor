#include "stdafx.h"
#include "TaskbarAvoidHelper.h"
#include <atlbase.h>
#include <atomic>
#include <mutex>
#include <algorithm>
#include <vector>
#include <string>

#ifndef COMPILE_FOR_WINXP
#include <UIAutomation.h>
#pragma comment(lib, "UIAutomationCore.lib")
#endif

struct CTaskbarAvoidHelper::SharedContext
{
    HWND h_taskbar{ nullptr };
    HWND h_self{ nullptr };
    HANDLE stop_event{ nullptr };
    std::atomic<bool> stop_flag{ false };

    std::mutex mtx;
    std::vector<std::pair<int, int>> obstacles; // 屏幕绝对坐标区间 [L, R]
    ULONGLONG last_update_tick{ 0 };

    ~SharedContext()
    {
        if (stop_event != nullptr)
        {
            ::CloseHandle(stop_event);
            stop_event = nullptr;
        }
    }
};

#ifndef COMPILE_FOR_WINXP
namespace
{
    // 诊断日志：临时用于定位后台探测卡点（问题解决后移除或保留最小量）
    void DiagLog(const std::wstring& msg)
    {
        wchar_t tempDir[MAX_PATH]{};
        std::wstring path = L"C:\\ProgramData\\tm_avoid_diag.log";
        if (::GetTempPathW(MAX_PATH, tempDir) > 0)
            path = std::wstring(tempDir) + L"tm_avoid_diag.log";

        HANDLE hf = ::CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE)
            return;

        DWORD pid = ::GetCurrentProcessId();
        DWORD tid = ::GetCurrentThreadId();
        ULONGLONG now = ::GetTickCount64();
        wchar_t line[2048]{};
        swprintf_s(line, _countof(line), L"[%llu][pid=%lu tid=%lu] %s\r\n", now, pid, tid, msg.c_str());

        // 转为 UTF-8 便于直接阅读
        int u8len = ::WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
        if (u8len > 0)
        {
            std::string u8(u8len, '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, line, -1, u8.data(), u8len, nullptr, nullptr);
            DWORD written{ 0 };
            ::WriteFile(hf, u8.data(), static_cast<DWORD>(u8len - 1), &written, nullptr);
        }
        ::CloseHandle(hf);
    }

    std::wstring HrStr(HRESULT hr)
    {
        wchar_t buf[32]{};
        swprintf_s(buf, _countof(buf), L"0x%08X", static_cast<unsigned int>(hr));
        return std::wstring(buf);
    }

    void PushInterval(std::vector<std::pair<int, int>>& out, int left_scr, int right_scr)
    {
        if (right_scr > left_scr)
            out.emplace_back(left_scr, right_scr);
    }

    bool StartsWithNoCase(const std::wstring& s, const wchar_t* prefix)
    {
        size_t len = wcslen(prefix);
        if (s.size() < len)
            return false;
        return _wcsnicmp(s.c_str(), prefix, len) == 0;
    }

    struct Win32EnumContext
    {
        HWND h_taskbar{ nullptr };
        HWND h_self{ nullptr };
        DWORD self_pid{ 0 };
        DWORD explorer_pid{ 0 };
        RECT rc_taskbar{};
        int notify_left_screen{ 0 };
        int margin_x{ 4 };
        std::vector<std::pair<int, int>>* p_out{ nullptr };
    };

    void InspectThirdPartyWindow(HWND hwnd, Win32EnumContext& ctx)
    {
        if (hwnd == nullptr || hwnd == ctx.h_self)
            return;
        if (!::IsWindowVisible(hwnd))
            return;

        wchar_t cls[128]{};
        if (::GetClassNameW(hwnd, cls, 128) <= 0)
            return;

        std::wstring wcls(cls);
        if (wcls == L"#32770" || wcls == L"tooltips_class32" || wcls == L"#32768" || wcls == L"TaskListThumbnailWnd"
            || wcls == L"Progman" || wcls == L"WorkerW" || wcls == L"Shell_TrayWnd"
            || wcls == L"Shell_SecondaryTrayWnd" || StartsWithNoCase(wcls, L"Windows.UI.Core.")
            || wcls == L"XamlExplorerHostIslandWindow" || wcls == L"WindowsInternal.ComposableShell.Experiences.TextInput.InputApp")
            return;

        DWORD pid{ 0 };
        ::GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0 || pid == ctx.self_pid || pid == ctx.explorer_pid)
            return;

        RECT r{};
        if (!::GetWindowRect(hwnd, &r))
            return;

        int w = r.right - r.left;
        int h = r.bottom - r.top;
        int taskbar_w = ctx.rc_taskbar.right - ctx.rc_taskbar.left;
        int taskbar_h = ctx.rc_taskbar.bottom - ctx.rc_taskbar.top;
        if (w <= 0 || h <= 0 || taskbar_w <= 0 || taskbar_h <= 0)
            return;

        int band_top = ctx.rc_taskbar.top - taskbar_h / 4;
        int band_bottom = ctx.rc_taskbar.bottom + taskbar_h / 4;
        if (r.top < band_top || r.bottom > band_bottom)
            return;

        if (w > taskbar_w * 45 / 100 || w < taskbar_h / 3)
            return;

        if (r.left >= ctx.notify_left_screen - ctx.margin_x)
            return;
        if (r.right <= ctx.rc_taskbar.left)
            return;

        int left_scr = (std::max)(static_cast<int>(r.left), static_cast<int>(ctx.rc_taskbar.left));
        int right_scr = (std::min)(static_cast<int>(r.right), ctx.notify_left_screen - ctx.margin_x);
        if (ctx.p_out != nullptr)
            PushInterval(*ctx.p_out, left_scr, right_scr);
    }

    static BOOL CALLBACK EnumThirdPartyChildProc(HWND hwnd, LPARAM lParam)
    {
        auto* ctx = reinterpret_cast<Win32EnumContext*>(lParam);
        if (ctx != nullptr)
            InspectThirdPartyWindow(hwnd, *ctx);
        return TRUE;
    }

    static BOOL CALLBACK EnumThirdPartyTopProc(HWND hwnd, LPARAM lParam)
    {
        auto* ctx = reinterpret_cast<Win32EnumContext*>(lParam);
        if (ctx != nullptr)
            InspectThirdPartyWindow(hwnd, *ctx);
        return TRUE;
    }

    // 使用 UIA 缓存请求一次批量拉取按钮属性（避免逐个属性跨进程 RPC 往返造成的秒级延迟）
    void CollectUiaButtonRectsCached(IUIAutomation* pAuto, IUIAutomationElement* pRoot, IUIAutomationCondition* pCond,
        IUIAutomationCacheRequest* pCache, const RECT& rc_taskbar, int notify_left_screen, int margin_x,
        std::vector<std::pair<int, int>>& out)
    {
        if (pAuto == nullptr || pRoot == nullptr || pCond == nullptr || pCache == nullptr)
            return;

        ULONGLONG t0 = ::GetTickCount64();
        CComPtr<IUIAutomationElementArray> pArray;
        HRESULT hrFind = pRoot->FindAllBuildCache(TreeScope_Descendants, pCond, pCache, &pArray);
        DiagLog(L"FindAllBuildCache hr=" + HrStr(hrFind) + L" ms=" + std::to_wstring(::GetTickCount64() - t0));
        if (FAILED(hrFind) || pArray == nullptr)
            return;

        int count{ 0 };
        if (FAILED(pArray->get_Length(&count)) || count <= 0)
        {
            DiagLog(L"get_Length failed or count=0, count=" + std::to_wstring(count));
            return;
        }
        DiagLog(L"Uia count=" + std::to_wstring(count));

        int taskbar_h = rc_taskbar.bottom - rc_taskbar.top;
        for (int i = 0; i < count; ++i)
        {
            CComPtr<IUIAutomationElement> pEl;
            if (FAILED(pArray->GetElement(i, &pEl)) || pEl == nullptr)
                continue;

            BOOL is_offscreen{ FALSE };
            if (FAILED(pEl->get_CachedIsOffscreen(&is_offscreen)) || is_offscreen)
                continue;

            RECT r{};
            if (FAILED(pEl->get_CachedBoundingRectangle(&r)))
                continue;
            if ((r.right - r.left) <= 4 || (r.bottom - r.top) <= 4)
                continue;

            double cy = (r.top + r.bottom) / 2.0;
            if (cy <= rc_taskbar.top - taskbar_h / 8 || cy >= rc_taskbar.bottom + taskbar_h / 8)
                continue;
            if (r.left >= notify_left_screen - margin_x)
                continue;

            CComBSTR bstrAid;
            pEl->get_CachedAutomationId(&bstrAid);
            std::wstring aid(bstrAid.m_str != nullptr ? bstrAid.m_str : L"");
            if (StartsWithNoCase(aid, L"SystemTray") || StartsWithNoCase(aid, L"NotifyItem"))
                continue;

            CComBSTR bstrCls;
            pEl->get_CachedClassName(&bstrCls);
            std::wstring cls(bstrCls.m_str != nullptr ? bstrCls.m_str : L"");
            if (cls == L"#32770")
                continue;

            int left_scr = (std::max)(static_cast<int>(r.left), static_cast<int>(rc_taskbar.left));
            int right_scr = (std::min)(static_cast<int>(r.right), notify_left_screen - margin_x);
            PushInterval(out, left_scr, right_scr);
        }
        DiagLog(L"CollectUiaButtonRectsCached done, out intervals=" + std::to_wstring(out.size()) + L" totalMs=" + std::to_wstring(::GetTickCount64() - t0));
    }

    void ProbeLoop(std::shared_ptr<CTaskbarAvoidHelper::SharedContext> ctx)
    {
        DiagLog(L"ProbeLoop STARTED!");
        // 后台线程调用跨进程 UIA 必须使用 MTA，STA 无线程消息泵会导致 RPC 卡死/超时
        HRESULT hr_com = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DiagLog(L"CoInitializeEx hr=" + HrStr(hr_com));
        bool need_uninit = SUCCEEDED(hr_com);

        CComPtr<IUIAutomation> pAuto;
        HRESULT hr_create = ::CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation, reinterpret_cast<void**>(&pAuto));
        DiagLog(L"CoCreateInstance(CUIAutomation) hr=" + HrStr(hr_create));

        CComPtr<IUIAutomationCondition> pCond;
        CComPtr<IUIAutomationCacheRequest> pCache;
        if (pAuto != nullptr)
        {
            VARIANT condVal;
            ::VariantInit(&condVal);
            condVal.vt = VT_I4;
            condVal.lVal = 50000L; // UIA_ButtonControlTypeId
            HRESULT hr_cond = pAuto->CreatePropertyCondition(UIA_ControlTypePropertyId, condVal, &pCond);
            ::VariantClear(&condVal);
            DiagLog(L"CreatePropertyCondition hr=" + HrStr(hr_cond));

            if (SUCCEEDED(pAuto->CreateCacheRequest(&pCache)) && pCache != nullptr)
            {
                pCache->AddProperty(UIA_BoundingRectanglePropertyId);
                pCache->AddProperty(UIA_IsOffscreenPropertyId);
                pCache->AddProperty(UIA_AutomationIdPropertyId);
                pCache->AddProperty(UIA_ClassNamePropertyId);
            }
        }

        DWORD self_pid = ::GetCurrentProcessId();
        DWORD explorer_pid{ 0 };
        HWND h_tray_main = ::FindWindowW(L"Shell_TrayWnd", nullptr);
        if (h_tray_main != nullptr)
            ::GetWindowThreadProcessId(h_tray_main, &explorer_pid);

        int loopIdx = 0;
        while (!ctx->stop_flag.load())
        {
            ++loopIdx;
            bool verbose = (loopIdx <= 5) || (loopIdx % 10 == 0);
            ULONGLONG loopT0 = ::GetTickCount64();
            // Explorer 重启后任务栏句柄会变，自动重取
            HWND h_taskbar_cur = ctx->h_taskbar;
            if (!::IsWindow(h_taskbar_cur))
            {
                h_taskbar_cur = ::FindWindowW(L"Shell_TrayWnd", nullptr);
                ctx->h_taskbar = h_taskbar_cur;
                if (h_taskbar_cur != nullptr)
                    ::GetWindowThreadProcessId(h_taskbar_cur, &explorer_pid);
            }

            RECT rc_taskbar{};
            if (h_taskbar_cur != nullptr && ::GetWindowRect(h_taskbar_cur, &rc_taskbar)
                && (rc_taskbar.right - rc_taskbar.left) > 100 && (rc_taskbar.bottom - rc_taskbar.top) > 10)
            {
                int taskbar_h = rc_taskbar.bottom - rc_taskbar.top;
                int margin_x = (std::max)(2, taskbar_h / 24);

                HWND h_notify = ::FindWindowExW(h_taskbar_cur, nullptr, L"TrayNotifyWnd", nullptr);
                RECT rc_notify{};
                int notify_left_screen{ 0 };
                if (h_notify != nullptr && ::GetWindowRect(h_notify, &rc_notify) && rc_notify.right > rc_notify.left)
                    notify_left_screen = rc_notify.left;
                else
                    notify_left_screen = rc_taskbar.right - taskbar_h * 3;

                std::vector<std::pair<int, int>> obstacles;

                // 1. 系统任务栏按钮（仅保留能放入通知区左侧的部分，区间均为屏幕绝对坐标）
                if (verbose)
                    DiagLog(L"loop " + std::to_wstring(loopIdx) + L" before ElementFromHandle, h_taskbar=" + std::to_wstring(reinterpret_cast<UINT_PTR>(h_taskbar_cur))
                        + L" rc=[" + std::to_wstring(rc_taskbar.left) + L"," + std::to_wstring(rc_taskbar.right) + L"] notifyL=" + std::to_wstring(notify_left_screen));
                if (pAuto != nullptr)
                {
                    CComPtr<IUIAutomationElement> pRoot;
                    ULONGLONG tElem = ::GetTickCount64();
                    HRESULT hrElem = pAuto->ElementFromHandle(h_taskbar_cur, &pRoot);
                    if (verbose)
                        DiagLog(L"ElementFromHandle hr=" + HrStr(hrElem) + L" ms=" + std::to_wstring(::GetTickCount64() - tElem));
                    if (SUCCEEDED(hrElem) && pRoot != nullptr)
                    {
                        CollectUiaButtonRectsCached(pAuto, pRoot, pCond, pCache, rc_taskbar, notify_left_screen, margin_x, obstacles);
                    }
                }

                if (verbose)
                    DiagLog(L"before EnumWindows/EnumChildWindows, uia obstacles=" + std::to_wstring(obstacles.size()));

                // 2. 第三方程序嵌入任务栏的其他窗口（屏幕绝对坐标）
                Win32EnumContext enum_ctx;
                enum_ctx.h_taskbar = h_taskbar_cur;
                enum_ctx.h_self = ctx->h_self;
                enum_ctx.self_pid = self_pid;
                enum_ctx.explorer_pid = explorer_pid;
                enum_ctx.rc_taskbar = rc_taskbar;
                enum_ctx.notify_left_screen = notify_left_screen;
                enum_ctx.margin_x = margin_x;
                enum_ctx.p_out = &obstacles;

                ::EnumChildWindows(h_taskbar_cur, EnumThirdPartyChildProc, reinterpret_cast<LPARAM>(&enum_ctx));
                ::EnumWindows(EnumThirdPartyTopProc, reinterpret_cast<LPARAM>(&enum_ctx));

                {
                    std::lock_guard<std::mutex> lock(ctx->mtx);
                    ctx->obstacles = std::move(obstacles);
                    ctx->last_update_tick = ::GetTickCount64();
                }
                if (verbose)
                {
                    std::wstring iv;
                    int shown = 0;
                    for (const auto& p : ctx->obstacles)
                    {
                        if (shown++ >= 30) break;
                        iv += L" [" + std::to_wstring(p.first) + L"," + std::to_wstring(p.second) + L"]";
                    }
                    DiagLog(L"loop " + std::to_wstring(loopIdx) + L" UPDATED last_update_tick=" + std::to_wstring(ctx->last_update_tick)
                        + L" totalObstacles=" + std::to_wstring(ctx->obstacles.size()) + L" ms=" + std::to_wstring(::GetTickCount64() - loopT0) + L" intervals:" + iv);
                }
            }
            else if (verbose)
            {
                DiagLog(L"loop skipped GetWindowRect check! h_taskbar_cur=" + std::to_wstring(reinterpret_cast<UINT_PTR>(h_taskbar_cur)));
            }

            // 500ms 更新一次，兼顾灵敏度与开销
            if (ctx->stop_event != nullptr)
            {
                if (::WaitForSingleObject(ctx->stop_event, 500) == WAIT_OBJECT_0)
                    break;
            }
            else
            {
                ::Sleep(500);
            }
        }

        pCache.Release();
        pCond.Release();
        pAuto.Release();
        if (need_uninit)
            ::CoUninitialize();
    }

    struct MergedRanges
    {
        std::vector<std::pair<int, int>> merged;
        std::vector<std::pair<int, int>> gaps;
    };

    MergedRanges BuildRanges(const std::vector<std::pair<int, int>>& raw, int bound_left, int bound_right, int merge_gap)
    {
        MergedRanges res;
        std::vector<std::pair<int, int>> clipped;
        for (const auto& p : raw)
        {
            int l = (std::max)(p.first, bound_left);
            int r = (std::min)(p.second, bound_right);
            if (r > l)
                clipped.emplace_back(l, r);
        }
        if (clipped.empty())
        {
            if (bound_right > bound_left)
                res.gaps.emplace_back(bound_left, bound_right);
            return res;
        }

        std::sort(clipped.begin(), clipped.end(), [](const std::pair<int, int>& a, const std::pair<int, int>& b) { return a.first < b.first; });
        for (const auto& p : clipped)
        {
            if (res.merged.empty() || p.first > res.merged.back().second + merge_gap)
                res.merged.push_back(p);
            else
                res.merged.back().second = (std::max)(res.merged.back().second, p.second);
        }

        int cur = bound_left;
        for (const auto& m : res.merged)
        {
            if (m.first > cur)
                res.gaps.emplace_back(cur, m.first);
            if (m.second > cur)
                cur = m.second;
        }
        if (bound_right > cur)
            res.gaps.emplace_back(cur, bound_right);
        return res;
    }

    bool HasAnyOverlap(const std::vector<std::pair<int, int>>& merged, int x, int w, int extra)
    {
        for (const auto& m : merged)
        {
            if (x + w + extra <= m.first)
                break;
            if (x - extra < m.second && (x + w) > m.first - extra)
                return true;
        }
        return false;
    }
}
#endif // !COMPILE_FOR_WINXP

CTaskbarAvoidHelper::~CTaskbarAvoidHelper()
{
    Stop();
}

void CTaskbarAvoidHelper::Start(HWND h_taskbar, HWND h_self)
{
    Stop();
    if (h_taskbar == nullptr)
        return;

    auto ctx = std::make_shared<SharedContext>();
    ctx->h_taskbar = h_taskbar;
    ctx->h_self = h_self;
    ctx->stop_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);

#ifndef COMPILE_FOR_WINXP
    m_ctx = ctx;
    m_thread = std::thread(ProbeLoop, ctx);
#endif
    ResetState();
}

void CTaskbarAvoidHelper::Stop()
{
    auto ctx = m_ctx;
    m_ctx = nullptr;
    if (ctx == nullptr)
    {
        if (m_thread.joinable())
            m_thread.join();
        return;
    }

    ctx->stop_flag.store(true);
    if (ctx->stop_event != nullptr)
        ::SetEvent(ctx->stop_event);

    if (m_thread.joinable())
    {
        HANDLE h = reinterpret_cast<HANDLE>(m_thread.native_handle());
        if (h != nullptr && ::WaitForSingleObject(h, 800) == WAIT_OBJECT_0)
            m_thread.join();
        else
            m_thread.detach();
    }
}

void CTaskbarAvoidHelper::ResetState()
{
    m_anchor_mode = 0;
    m_anchor_pos = 0;
    m_home_idle_since = 0;
}

int CTaskbarAvoidHelper::Compute(int origin_screen_left, int width, int bound_screen_left, int bound_screen_right,
    int scope, int pad_px, int cur_screen_left, bool& out_has_place)
{
    out_has_place = false;
    if (width <= 0 || bound_screen_right <= bound_screen_left)
        return cur_screen_left;
    if (pad_px < 2)
        pad_px = 2;

#ifndef COMPILE_FOR_WINXP
    std::vector<std::pair<int, int>> snapshot;
    ULONGLONG last_tick{ 0 };
    if (m_ctx != nullptr)
    {
        std::lock_guard<std::mutex> lock(m_ctx->mtx);
        snapshot = m_ctx->obstacles;
        last_tick = m_ctx->last_update_tick;
    }

    // 探测数据尚未就绪或超时：先保持当前实际位置（不触发隐藏），数据恢复后下一轮立即修正
    if (last_tick == 0 || (::GetTickCount64() - last_tick) > 15000)
    {
        static ULONGLONG s_lastNotReadyLog = 0;
        if (::GetTickCount64() - s_lastNotReadyLog > 2000)
        {
            s_lastNotReadyLog = ::GetTickCount64();
            DiagLog(L"Compute NOT_READY: m_ctx_null=" + std::to_wstring(m_ctx == nullptr ? 1 : 0)
                + L" last_tick=" + std::to_wstring(last_tick) + L" now=" + std::to_wstring(::GetTickCount64())
                + L" curL=" + std::to_wstring(cur_screen_left) + L" w=" + std::to_wstring(width));
        }
        m_anchor_mode = 0;
        out_has_place = true;
        return cur_screen_left;
    }

    if (bound_screen_right - bound_screen_left < width)
    {
        m_anchor_mode = 0;
        out_has_place = false;
        return bound_screen_left;
    }

    auto ranges = BuildRanges(snapshot, bound_screen_left, bound_screen_right, pad_px * 2);
    ULONGLONG now = ::GetTickCount64();

    int mid_line = (bound_screen_left + bound_screen_right) / 2;
    bool origin_no_overlap = !HasAnyOverlap(ranges.merged, origin_screen_left, width, pad_px);
    bool origin_match_scope = true;
    if (scope == 1)
        origin_match_scope = (origin_screen_left + width / 2) < mid_line;
    else if (scope == 2)
        origin_match_scope = (origin_screen_left + width / 2) >= mid_line;
    bool origin_ok_stay = origin_no_overlap && origin_match_scope;

    struct Candidate
    {
        int left;
        int anchor_mode;
        int anchor_pos;
        int tier;
        int dist;
    };

    auto findBestCandidate = [&](Candidate& best) -> bool
    {
        std::vector<Candidate> cands;
        for (const auto& g : ranges.gaps)
        {
            int seg_w = g.second - g.first;
            if (seg_w < width + 2 * pad_px)
                continue;
            int lo = g.first + pad_px;
            int hi = g.second - width - pad_px;
            int cx{ 0 }, mode{ 1 }, apos{ 0 };
            if (g.second <= origin_screen_left + width / 2)
            {
                mode = 2; // 首选原位左侧的空位：右边缘锚定
                apos = g.second - pad_px;
                cx = apos - width;
            }
            else
            {
                mode = 1; // 首选原位右侧的空位：左边缘锚定
                apos = lo;
                cx = apos;
            }
            cx = (std::max)(lo, (std::min)(hi, cx));
            apos = (mode == 2) ? (cx + width) : cx;

            int tier{ 0 };
            int center = (g.first + g.second) / 2;
            if (scope == 1)
                tier = (center < mid_line) ? 0 : 1;
            else if (scope == 2)
                tier = (center >= mid_line) ? 0 : 1;

            int dist = (cx > origin_screen_left) ? (cx - origin_screen_left) : (origin_screen_left - cx);
            cands.push_back({ cx, mode, apos, tier, dist });
        }

        if (cands.empty())
            return false;

        std::sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b)
        {
            if (a.tier != b.tier) return a.tier < b.tier;
            return a.dist < b.dist;
        });
        best = cands.front();
        return true;
    };

    auto applyCandidate = [&](const Candidate& c)
    {
        m_anchor_mode = c.anchor_mode;
        m_anchor_pos = c.anchor_pos;
        m_home_idle_since = 0;
    };

    auto clampLeft = [&](int pos) -> int
    {
        int max_left = (std::max)(bound_screen_left, bound_screen_right - width);
        return (std::max)(bound_screen_left, (std::min)(pos, max_left));
    };

    static ULONGLONG s_lastCalcLog = 0;
    if (::GetTickCount64() - s_lastCalcLog > 1500)
    {
        s_lastCalcLog = ::GetTickCount64();
        std::wstring ms = L"";
        for (size_t i = 0; i < ranges.merged.size() && i < 6; ++i)
            ms += L" [" + std::to_wstring(ranges.merged[i].first) + L"," + std::to_wstring(ranges.merged[i].second) + L"]";
        DiagLog(L"Compute detail: originL=" + std::to_wstring(origin_screen_left) + L" w=" + std::to_wstring(width)
            + L" anchorMode=" + std::to_wstring(m_anchor_mode) + L" origNoOverlap=" + std::to_wstring(origin_no_overlap ? 1 : 0)
            + L" mergedCount=" + std::to_wstring(ranges.merged.size()) + L" merged:" + ms);
    }

    if (m_anchor_mode == 0)
    {
        if (origin_ok_stay)
        {
            out_has_place = true;
            m_home_idle_since = 0;
            return clampLeft(origin_screen_left);
        }

        Candidate best{};
        if (findBestCandidate(best))
        {
            applyCandidate(best);
            out_has_place = true;
            return clampLeft((m_anchor_mode == 2) ? (m_anchor_pos - width) : m_anchor_pos);
        }

        // 没有任何空位能完整放下该宽度：明确告知放不下（由上层精简或隐藏，绝不原位重叠）
        out_has_place = false;
        return clampLeft(cur_screen_left);
    }
    else
    {
        int anchored_left = clampLeft((m_anchor_mode == 2) ? (m_anchor_pos - width) : m_anchor_pos);
        // 优先保持锚点位置（宽度变化时只向一侧伸缩，位置不漂）；若锚点处已被新按钮挤压再看实际当前位置
        int cur_left = anchored_left;
        if (HasAnyOverlap(ranges.merged, cur_left, width, pad_px / 2) && !HasAnyOverlap(ranges.merged, cur_screen_left, width, pad_px / 2))
            cur_left = clampLeft(cur_screen_left);

        if (!HasAnyOverlap(ranges.merged, cur_left, width, pad_px / 2))
        {
            bool home_roomy = origin_ok_stay && !HasAnyOverlap(ranges.merged, origin_screen_left, width, pad_px * 4);
            if (home_roomy)
            {
                if (m_home_idle_since == 0)
                    m_home_idle_since = now;
                if (now - m_home_idle_since >= 5000)
                {
                    m_anchor_mode = 0;
                    m_home_idle_since = 0;
                    out_has_place = true;
                    return clampLeft(origin_screen_left);
                }
            }
            else
            {
                m_home_idle_since = 0;
            }
            out_has_place = true;
            return cur_left;
        }

        Candidate best{};
        if (findBestCandidate(best))
        {
            applyCandidate(best);
            out_has_place = true;
            return clampLeft((m_anchor_mode == 2) ? (m_anchor_pos - width) : m_anchor_pos);
        }

        m_anchor_mode = 0;
        m_home_idle_since = 0;
        out_has_place = false;
        return clampLeft(cur_left);
    }
#else
    (void)scope; (void)pad_px; (void)cur_screen_left;
    out_has_place = true;
    return origin_screen_left;
#endif
}