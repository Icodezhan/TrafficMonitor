#include "stdafx.h"
#include "Win11TaskbarDlg.h"
#include "WindowsSettingHelper.h"

#include <UIAutomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <memory>
#include <thread>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

std::optional<CWin11TaskbarDlg::TrayAnchor> CWin11TaskbarDlg::ReadSecondaryTrayAnchor(HWND taskbar)
{
    // UI Automation returns physical screen coordinates. Resolve this API
    // at runtime so older versions of Windows can still load TrafficMonitor.
    static const auto set_dpi_context = reinterpret_cast<decltype(&::SetThreadDpiAwarenessContext)>(
        ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    if (!set_dpi_context || !set_dpi_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        return std::nullopt;

    RECT bar{};
    if (!::GetWindowRect(taskbar, &bar) || bar.right <= bar.left || bar.bottom <= bar.top)
        return std::nullopt;

    using Microsoft::WRL::ComPtr;
    ComPtr<IUIAutomation> automation;
    if (FAILED(::CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(automation.GetAddressOf()))))
        return std::nullopt;

    ComPtr<IUIAutomation2> timeouts;
    if (SUCCEEDED(automation.As(&timeouts)))
    {
        timeouts->put_ConnectionTimeout(1000);
        timeouts->put_TransactionTimeout(1000);
    }

    auto icon_condition = [&automation](const wchar_t* id, IUIAutomationCondition** condition) {
        VARIANT value{};
        value.vt = VT_BSTR;
        value.bstrVal = ::SysAllocString(id);
        if (!value.bstrVal)
            return E_OUTOFMEMORY;

        const HRESULT result = automation->CreatePropertyCondition(UIA_AutomationIdPropertyId, value, condition);
        ::VariantClear(&value);
        return result;
    };

    ComPtr<IUIAutomationElement> root;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> system_icon, notify_icon, condition;
    if (FAILED(automation->ElementFromHandle(taskbar, &root)) ||
        FAILED(automation->CreateCacheRequest(&cache)) ||
        FAILED(cache->put_AutomationElementMode(AutomationElementMode_None)) ||
        FAILED(cache->AddProperty(UIA_BoundingRectanglePropertyId)) ||
        FAILED(cache->AddProperty(UIA_IsOffscreenPropertyId)) ||
        FAILED(cache->AddProperty(UIA_FrameworkIdPropertyId)) ||
        FAILED(icon_condition(L"SystemTrayIcon", system_icon.GetAddressOf())) ||
        FAILED(icon_condition(L"NotifyItemIcon", notify_icon.GetAddressOf())) ||
        FAILED(automation->CreateOrCondition(system_icon.Get(), notify_icon.Get(), &condition)))
        return std::nullopt;

    ComPtr<IUIAutomationElementArray> elements;
    int count{};
    if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, condition.Get(), cache.Get(), &elements)) ||
        !elements || FAILED(elements->get_Length(&count)))
        return std::nullopt;

    LONG left = bar.right;
    for (int i = 0; i < count; ++i)
    {
        ComPtr<IUIAutomationElement> element;
        BOOL offscreen{};
        RECT icon{};
        if (FAILED(elements->GetElement(i, &element)) || !element ||
            FAILED(element->get_CachedIsOffscreen(&offscreen)) || offscreen ||
            FAILED(element->get_CachedBoundingRectangle(&icon)) ||
            icon.left < bar.left || icon.right > bar.right || icon.right <= icon.left ||
            icon.top < bar.top || icon.bottom > bar.bottom || icon.bottom <= icon.top)
            continue;

        BSTR framework_raw{};
        const HRESULT framework_result = element->get_CachedFrameworkId(&framework_raw);
        const std::unique_ptr<OLECHAR, decltype(&::SysFreeString)> framework(framework_raw, &::SysFreeString);
        if (SUCCEEDED(framework_result) && framework && wcscmp(framework.get(), L"XAML") == 0)
            left = (std::min)(left, icon.left);
    }

    if (left == bar.right)
        return std::nullopt;

    return TrayAnchor{ left - bar.left, bar.right - bar.left };
}

std::optional<int> CWin11TaskbarDlg::GetSecondaryTrayLeft()
{
    const auto now = ::GetTickCount64();
    if (m_pending_tray_anchor.valid() &&
        m_pending_tray_anchor.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
    {
        try
        {
            m_secondary_tray_anchor = m_pending_tray_anchor.get();
        }
        catch (const std::exception&)
        {
            m_secondary_tray_anchor.reset();
        }
    }

    if (!m_pending_tray_anchor.valid() && now >= m_next_tray_query)
    {
        m_next_tray_query = now + 500;

        // Cross-process UI Automation must not block or reenter the taskbar dialog.
        // The worker owns its request and never accesses the dialog.
        std::packaged_task<std::optional<TrayAnchor>()> query([taskbar = m_hTaskbar]() -> std::optional<TrayAnchor> {
            if (FAILED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
                return std::nullopt;

            const auto anchor = ReadSecondaryTrayAnchor(taskbar);
            ::CoUninitialize();
            return anchor;
        });
        auto result = query.get_future();
        try
        {
            std::thread(std::move(query)).detach();
            m_pending_tray_anchor = std::move(result);
        }
        catch (const std::system_error&)
        {
            // Retry on the next interval if the worker could not start.
        }
    }

    if (!m_secondary_tray_anchor)
        return std::nullopt;

    // Convert the physical offset to the coordinates used by this dialog.
    return ::MulDiv(m_secondary_tray_anchor->left, m_rcTaskbar.Width(), m_secondary_tray_anchor->taskbar_width);
}

void CWin11TaskbarDlg::AdjustTaskbarWndPos(bool force_adjust)
{
    m_rcNotify.SetRectEmpty();
    ::GetWindowRect(m_hNotify, m_rcNotify);
    ::GetWindowRect(m_hStart, m_rcStart);
    m_rcStart.MoveToXY(m_rcStart.left - m_rcTaskbar.left, m_rcStart.top - m_rcTaskbar.top);

    //设置窗口大小
    m_rect.right = m_rect.left + m_window_width;
    m_rect.bottom = m_rect.top + m_window_height;
    const bool taskbar_centered = CWindowsSettingHelper::IsTaskbarCenterAlign();
    const bool place_next_to_tray = !theApp.m_taskbar_data.tbar_wnd_on_left || !taskbar_centered;
    const auto secondary_tray_left = place_next_to_tray && m_is_secondary_display && m_rcNotify.IsRectEmpty()
        ? GetSecondaryTrayLeft() : std::nullopt;

    int notify_x_pos = m_rcNotify.IsRectEmpty() ? 0 : m_rcNotify.left - m_rcTaskbar.left;
    if (notify_x_pos == 0)
        notify_x_pos = m_rcTaskbar.Width() - DPI(m_is_secondary_display ? 88 : theApp.m_taskbar_data.taskbar_right_space_win11);

    const int tray_left = secondary_tray_left.value_or(notify_x_pos);
    const bool using_secondary_anchor = secondary_tray_left.has_value();
    if (force_adjust || tray_left != m_last_tray_left || using_secondary_anchor != m_used_secondary_anchor ||
        m_rcStart.left != m_last_start_pos)
    {
        m_last_tray_left = tray_left;
        m_used_secondary_anchor = using_secondary_anchor;
        m_last_start_pos = m_rcStart.left;
        if (place_next_to_tray)
        {
            int right = using_secondary_anchor ? tray_left - DPI(4) : tray_left + 2;
            if (theApp.m_taskbar_data.avoid_overlap_with_widgets && CWindowsSettingHelper::IsTaskbarWidgetsBtnShown() && !taskbar_centered)
                right -= DPI(theApp.m_taskbar_data.taskbar_left_space_win11);
            m_rect.MoveToX(right - m_rect.Width());
        }
        //任务栏窗口显示在左侧时
        else
        {
            //靠近“开始”按钮
            if (theApp.m_taskbar_data.tbar_wnd_snap)
            {
                m_rect.MoveToX(m_rcStart.left - m_rect.Width() - 2);
            }
            //靠近最左侧
            else
            {
                if (CWindowsSettingHelper::IsTaskbarWidgetsBtnShown())
                    m_rect.MoveToX(2 + DPI(theApp.m_taskbar_data.taskbar_left_space_win11));
                else
                    m_rect.MoveToX(2);
            }
        }
        // Keep the saved offset for the old layout. A measured secondary tray
        // already includes the space that the manual offset had to reserve.
        if (!using_secondary_anchor)
            m_rect.MoveToX(m_rect.left + DPI(theApp.m_taskbar_data.window_offset_left));
        ////确保水平方向不超出屏幕边界
        //if (m_rect.left < 0)
        //    m_rect.MoveToX(0);
        //if (m_rcTaskbar.Width() > m_rect.Width() && m_rect.right > m_rcTaskbar.Width())
        //    m_rect.MoveToX(m_rcTaskbar.Width() - m_rect.Width());

        //设置任务栏窗口的垂直位置
        //注：这里加上(m_rcTaskbar.Height() - rcStart.Height())用于修正Windows11 build 22621版本后触屏设备任务栏窗口位置不正确的问题。
        //在这种情况下m_rcTaskbar的高度要大于m_rcBar的高度，正常情况下，它们的高度相同
        //但是当任务栏上没有任何图标时，m_rcBar的高度会变为0，因此使用rcStart代替
        m_rect.MoveToY((m_rcStart.Height() - m_rect.Height()) / 2 + (m_rcTaskbar.Height() - m_rcStart.Height()) + DPI(theApp.m_taskbar_data.window_offset_top));
        ////确保垂直方向不超出屏幕边界
        //if (m_rect.top < 0)
        //    m_rect.MoveToY(0);
        //if (m_rcTaskbar.Height() > m_rect.Height() && m_rect.bottom > m_rcTaskbar.Height())
        //    m_rect.MoveToY(m_rcTaskbar.Height() - m_rect.Height());

        MoveWindow(m_rect);
    }
}

void CWin11TaskbarDlg::InitTaskbarWnd()
{
    m_hNotify = ::FindWindowEx(m_hTaskbar, 0, L"TrayNotifyWnd", NULL);
    m_hStart = ::FindWindowEx(m_hTaskbar, nullptr, L"Start", NULL);
    ::GetWindowRect(m_hNotify, m_rcNotify);
}

void CWin11TaskbarDlg::ResetTaskbarPos()
{
}

HWND CWin11TaskbarDlg::GetParentHwnd()
{
    return m_hTaskbar;
}

void CWin11TaskbarDlg::CheckTaskbarOnTopOrBottom()
{
    m_taskbar_on_top_or_bottom = true;
}
