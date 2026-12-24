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
    HANDLE stop_event{ nullptr };      // 手动重置事件，用于停止时立即唤醒后台等待
    std::atomic<bool> stop_flag{ false };

    std::mutex mtx;                    // 保护 obstacles 与 last_update_tick
    std::vector<std::pair<int, int>> obstacles; // 相对任务栏左边缘的占用区间 [L, R]
    ULONGLONG last_update_tick{ 0 };   // 最后一次成功完成探测的 GetTickCount64()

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
    void PushInterval(std::vector<std::pair<int, int>>& out, int left_rel, int right_rel)
    {
        if (right_rel > left_rel)
            out.emplace_back(left_rel, right_rel);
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

    // 检查一个 Win32 窗口是否为“第三方程序嵌入任务栏的窗口”，若是则加入占用列表
    void InspectThirdPartyWindow(HWND hwnd, Win32EnumContext& ctx)
    {
        if (hwnd == nullptr || hwnd == ctx.h_self)
            return;
        if (!::IsWindowVisible(hwnd))
            return;

        wchar_t cls[128]{};
        if (::GetClassNameW(hwnd, cls, 128) <= 0)
            return;

        // 排除临时弹层：工具提示、右键菜单、任务栏缩略图预览等，避免鼠标划过导致窗口频繁避让
        std::wstring wcls(cls);
        if (wcls == L"tooltips_class32" || wcls == L"#32768" || wcls == L"TaskListThumbnailWnd"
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

        // 垂直范围必须基本落在任务栏条带内（允许上下各超出 1/4 任务栏高度），排除正常应用大窗口
        int band_top = ctx.rc_taskbar.top - taskbar_h / 4;
        int band_bottom = ctx.rc_taskbar.bottom + taskbar_h / 4;
        if (r.top < band_top || r.bottom > band_bottom)
            return;

        // 排除超宽的桌面透明覆盖层（宽度超过任务栏 45% 视为覆盖层，不作避让对象）
        if (w > taskbar_w * 45 / 100 || w < taskbar_h / 3)
            return;

        // 必须在通知区左侧的任务栏区域内
        if (r.left >= ctx.notify_left_screen - ctx.margin_x)
            return;
        if (r.right <= ctx.rc_taskbar.left)
            return;

        int left_rel = (std::max)(static_cast<int>(r.left), static_cast<int>(ctx.rc_taskbar.left)) - static_cast<int>(ctx.rc_taskbar.left);
        int right_rel = (std::min)(static_cast<int>(r.right), ctx.notify_left_screen - ctx.margin_x) - static_cast<int>(ctx.rc_taskbar.left);
        if (ctx.p_out != nullptr)
            PushInterval(*ctx.p_out, left_rel, right_rel);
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

    // 通过 UI Automation 读取任务栏按钮的真实边界（XAML 绘制的按钮没有独立 HWND，只能用 UIA 读取）
    void CollectUiaButtonRects(IUIAutomation* pAuto, HWND h_taskbar, const RECT& rc_taskbar, int notify_left_screen, int margin_x,
        std::vector<std::pair<int, int>>& out)
    {
        if (pAuto == nullptr || h_taskbar == nullptr)
            return;

        CComPtr<IUIAutomationElement> pRoot;
        if (FAILED(pAuto->ElementFromHandle(h_taskbar, &pRoot)) || pRoot == nullptr)
            return;

        CComPtr<IUIAutomationCondition> pCond;
        VARIANT condVal;
        ::VariantInit(&condVal);
        condVal.vt = VT_I4;
        condVal.lVal = 50000L; // UIA_ButtonControlTypeId (ControlType=Button)
        HRESULT hr_cond = pAuto->CreatePropertyCondition(UIA_ControlTypePropertyId, condVal, &pCond);
        ::VariantClear(&condVal);
        if (FAILED(hr_cond) || pCond == nullptr)
            return;

        CComPtr<IUIAutomationElementArray> pArray;
        if (FAILED(pRoot->FindAll(TreeScope_Descendants, pCond, &pArray)) || pArray == nullptr)
            return;

        int count{ 0 };
        if (FAILED(pArray->get_Length(&count)) || count <= 0)
            return;

        for (int i = 0; i < count; ++i)
        {
            CComPtr<IUIAutomationElement> pEl;
            if (FAILED(pArray->GetElement(i, &pEl)) || pEl == nullptr)
                continue;

            BOOL is_offscreen{ FALSE };
            if (FAILED(pEl->get_CurrentIsOffscreen(&is_offscreen)) || is_offscreen)
                continue;

            // 原生 IUIAutomationElement::get_CurrentBoundingRectangle 返回屏幕物理像素 RECT
            RECT r{};
            if (FAILED(pEl->get_CurrentBoundingRectangle(&r)))
                continue;
            if ((r.right - r.left) <= 4 || (r.bottom - r.top) <= 4)
                continue;

            double cy = (r.top + r.bottom) / 2.0;
            if (cy <= rc_taskbar.top || cy >= rc_taskbar.bottom)
                continue;
            if (r.left >= notify_left_screen - margin_x)
                continue;

            // 排除系统托盘区域按钮（双重保险，避免托盘图标被当作需要避让的目标）
            CComBSTR bstrAid;
            pEl->get_CurrentAutomationId(&bstrAid);
            std::wstring aid(bstrAid.m_str != nullptr ? bstrAid.m_str : L"");
            if (StartsWithNoCase(aid, L"SystemTray") || StartsWithNoCase(aid, L"NotifyItem"))
                continue;

            CComBSTR bstrCls;
            pEl->get_CurrentClassName(&bstrCls);
            std::wstring cls(bstrCls.m_str != nullptr ? bstrCls.m_str : L"");
            if (cls == L"#32770") // 对话框窗口类（排除自身或其他浮窗）
                continue;

            int taskbar_w = static_cast<int>(rc_taskbar.right - rc_taskbar.left);
            int left_rel = static_cast<int>(r.left - rc_taskbar.left);
            int right_rel = static_cast<int>(r.right - rc_taskbar.left);
            if (left_rel < 0) left_rel = 0;
            if (right_rel > taskbar_w) right_rel = taskbar_w;
            PushInterval(out, left_rel, right_rel);
        }
    }

    void ProbeLoop(std::shared_ptr<CTaskbarAvoidHelper::SharedContext> ctx)
    {
        // UIA 客户端在 STA 线程中初始化 COM 最稳妥
        HRESULT hr_com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool need_uninit = SUCCEEDED(hr_com);

        CComPtr<IUIAutomation> pAuto;
        ::CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation, reinterpret_cast<void**>(&pAuto));

        DWORD self_pid = ::GetCurrentProcessId();
        DWORD explorer_pid{ 0 };
        HWND h_tray_main = ::FindWindowW(L"Shell_TrayWnd", nullptr);
        if (h_tray_main != nullptr)
            ::GetWindowThreadProcessId(h_tray_main, &explorer_pid);

        while (!ctx->stop_flag.load())
        {
            RECT rc_taskbar{};
            if (::IsWindow(ctx->h_taskbar) && ::GetWindowRect(ctx->h_taskbar, &rc_taskbar)
                && (rc_taskbar.right - rc_taskbar.left) > 100 && (rc_taskbar.bottom - rc_taskbar.top) > 10)
            {
                int taskbar_h = rc_taskbar.bottom - rc_taskbar.top;
                int margin_x = (std::max)(2, taskbar_h / 24);

                HWND h_notify = ::FindWindowExW(ctx->h_taskbar, nullptr, L"TrayNotifyWnd", nullptr);
                RECT rc_notify{};
                int notify_left_screen{ 0 };
                if (h_notify != nullptr && ::GetWindowRect(h_notify, &rc_notify) && rc_notify.right > rc_notify.left)
                    notify_left_screen = rc_notify.left;
                else
                    notify_left_screen = rc_taskbar.right - taskbar_h * 3; // 副屏无通知区时的兜底右边界

                std::vector<std::pair<int, int>> obstacles;

                // 1. 系统 XAML 任务栏按钮（开始、搜索、小工具、应用任务按钮等）
                if (pAuto != nullptr)
                    CollectUiaButtonRects(pAuto, ctx->h_taskbar, rc_taskbar, notify_left_screen, margin_x, obstacles);

                // 2. 其他第三方程序嵌入任务栏的窗口
                Win32EnumContext enum_ctx;
                enum_ctx.h_taskbar = ctx->h_taskbar;
                enum_ctx.h_self = ctx->h_self;
                enum_ctx.self_pid = self_pid;
                enum_ctx.explorer_pid = explorer_pid;
                enum_ctx.rc_taskbar = rc_taskbar;
                enum_ctx.notify_left_screen = notify_left_screen;
                enum_ctx.margin_x = margin_x;
                enum_ctx.p_out = &obstacles;

                ::EnumChildWindows(ctx->h_taskbar, EnumThirdPartyChildProc, reinterpret_cast<LPARAM>(&enum_ctx));
                ::EnumWindows(EnumThirdPartyTopProc, reinterpret_cast<LPARAM>(&enum_ctx));

                {
                    std::lock_guard<std::mutex> lock(ctx->mtx);
                    ctx->obstacles = std::move(obstacles);
                    ctx->last_update_tick = ::GetTickCount64();
                }
            }

            // 等待 1000ms，若收到停止信号则立即退出
            if (ctx->stop_event != nullptr)
            {
                if (::WaitForSingleObject(ctx->stop_event, 1000) == WAIT_OBJECT_0)
                    break;
            }
            else
            {
                ::Sleep(1000);
            }
        }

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
        // 最多等待 800ms；若后台 UIA 查询极端卡顿，则分离线程，线程只操作 shared_ptr 管理的 ctx，不会访问已析构的 this
        HANDLE h = reinterpret_cast<HANDLE>(m_thread.native_handle());
        if (h != nullptr && ::WaitForSingleObject(h, 800) == WAIT_OBJECT_0)
        {
            m_thread.join();
        }
        else
        {
            m_thread.detach();
        }
    }
}

void CTaskbarAvoidHelper::ResetState()
{
    m_anchor_mode = 0;
    m_anchor_pos = 0;
    m_home_idle_since = 0;
    m_last_fallback_time = 0;
}

int CTaskbarAvoidHelper::Compute(int origin_left, int width, int bound_left, int bound_right, int scope, int pad)
{
    if (width <= 0 || bound_right - bound_left <= 0)
        return origin_left;
    if (pad < 2)
        pad = 2;

#ifndef COMPILE_FOR_WINXP
    std::vector<std::pair<int, int>> snapshot;
    ULONGLONG last_tick{ 0 };
    if (m_ctx != nullptr)
    {
        std::lock_guard<std::mutex> lock(m_ctx->mtx);
        snapshot = m_ctx->obstacles;
        last_tick = m_ctx->last_update_tick;
    }

    // 尚无有效探测数据（刚启动 1 秒内）或探测线程异常停止（超过 15 秒未更新）时，保持原位
    if (last_tick == 0 || (::GetTickCount64() - last_tick) > 15000)
        return origin_left;

    // 极端情况：可用区域宽度放不下窗口，退化为不越出右侧通知区
    if (bound_right - bound_left < width)
    {
        m_anchor_mode = 0;
        int fallback = (std::max)(bound_left, (std::min)(origin_left, bound_right - width));
        return fallback;
    }

    auto ranges = BuildRanges(snapshot, bound_left, bound_right, pad * 2);
    ULONGLONG now = ::GetTickCount64();

    int mid_line = (bound_left + bound_right) / 2;
    bool origin_no_overlap = !HasAnyOverlap(ranges.merged, origin_left, width, pad);
    bool origin_match_scope = true;
    if (scope == 1)
        origin_match_scope = (origin_left + width / 2) < mid_line;
    else if (scope == 2)
        origin_match_scope = (origin_left + width / 2) >= mid_line;
    bool origin_ok_stay = origin_no_overlap && origin_match_scope;

    struct Candidate
    {
        int left;
        int anchor_mode;
        int anchor_pos;
        int tier;
        int dist;
    };

    auto findBestCandidate = [&](int pref_left, Candidate& best) -> bool
    {
        std::vector<Candidate> cands;
        for (const auto& g : ranges.gaps)
        {
            int seg_w = g.second - g.first;
            if (seg_w < width + 2 * pad)
                continue;
            int lo = g.first + pad;
            int hi = g.second - width - pad;
            int cx{ 0 }, mode{ 1 }, apos{ 0 };
            if (g.second <= pref_left + width / 2)
            {
                mode = 2;           // 在首选原位左侧的空位：右边缘锚定，远离左邻抖动，宽度变化向左伸
                apos = g.second - pad;
                cx = apos - width;
            }
            else
            {
                mode = 1;           // 在首选原位右侧的空位：左边缘锚定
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

            int dist = (cx > pref_left) ? (cx - pref_left) : (pref_left - cx);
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
        int max_left = (std::max)(bound_left, bound_right - width);
        return (std::max)(bound_left, (std::min)(pos, max_left));
    };

    if (m_anchor_mode == 0)
    {
        if (origin_ok_stay)
        {
            m_home_idle_since = 0;
            return origin_left;
        }

        Candidate best{};
        if (findBestCandidate(origin_left, best))
        {
            applyCandidate(best);
            return clampLeft((m_anchor_mode == 2) ? (m_anchor_pos - width) : m_anchor_pos);
        }

        // 所有空闲段都放不下整个窗口时，选最宽空闲段居中，并限制 10 秒内不重复兜底调整
        if (m_last_fallback_time == 0 || now - m_last_fallback_time > 10000)
        {
            m_last_fallback_time = now;
            int best_w{ -1 };
            std::pair<int, int> widest{ bound_left, bound_right };
            for (const auto& g : ranges.gaps)
            {
                if (g.second - g.first > best_w)
                {
                    best_w = g.second - g.first;
                    widest = g;
                }
            }
            int pos = widest.first + (best_w - width) / 2;
            pos = clampLeft(pos);
            m_anchor_mode = 1;
            m_anchor_pos = pos;
            m_home_idle_since = 0;
            return pos;
        }
        return clampLeft(origin_left);
    }
    else
    {
        int cur_left = (m_anchor_mode == 2) ? (m_anchor_pos - width) : m_anchor_pos;
        if (!HasAnyOverlap(ranges.merged, cur_left, width, pad / 2))
        {
            // 原位持续 5 秒宽敞无冲突且符合偏好时，才自动回原位（滞回防抖，不来回跳）
            bool home_roomy = origin_ok_stay && !HasAnyOverlap(ranges.merged, origin_left, width, pad * 4);
            if (home_roomy)
            {
                if (m_home_idle_since == 0)
                    m_home_idle_since = now;
                if (now - m_home_idle_since >= 5000)
                {
                    m_anchor_mode = 0;
                    m_home_idle_since = 0;
                    return origin_left;
                }
            }
            else
            {
                m_home_idle_since = 0;
            }
            return clampLeft(cur_left);
        }

        // 当前避让位置被新出现的按钮/窗口侵占了，立即寻找下一个不重叠的位置
        Candidate best{};
        if (findBestCandidate(origin_left, best))
        {
            applyCandidate(best);
            return clampLeft((m_anchor_mode == 2) ? (m_anchor_pos - width) : m_anchor_pos);
        }

        if (m_last_fallback_time == 0 || now - m_last_fallback_time > 10000)
        {
            m_last_fallback_time = now;
            int best_w{ -1 };
            std::pair<int, int> widest{ bound_left, bound_right };
            for (const auto& g : ranges.gaps)
            {
                if (g.second - g.first > best_w)
                {
                    best_w = g.second - g.first;
                    widest = g;
                }
            }
            int pos = widest.first + (best_w - width) / 2;
            pos = clampLeft(pos);
            m_anchor_mode = 1;
            m_anchor_pos = pos;
            m_home_idle_since = 0;
            return pos;
        }
        return clampLeft(cur_left);
    }
#else
    (void)scope; (void)bound_left; (void)bound_right; (void)pad;
    return origin_left;
#endif
}