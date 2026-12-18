#pragma once
#include "TaskBarDlg.h"
#include <future>
#include <optional>
class CWin11TaskbarDlg :
    public CTaskBarDlg
{
public:

private:
    // 通过 CTaskBarDlg 继承
    void InitTaskbarWnd() override;
    virtual void AdjustTaskbarWndPos(bool force_adjust) override;
    void ResetTaskbarPos() override;
    virtual HWND GetParentHwnd() override;

    HWND m_hNotify;     //任务栏通知区域的句柄
    HWND m_hStart;      //开始按钮的句柄
    CRect m_rcNotify;   //任务栏通知区域的矩形区域
    CRect m_rcStart;     //开始按钮的矩形区域
    struct TrayAnchor
    {
        int left;
        int taskbar_width;
    };

    static std::optional<TrayAnchor> ReadSecondaryTrayAnchor(HWND taskbar);
    std::optional<int> GetSecondaryTrayLeft();
    std::future<std::optional<TrayAnchor>> m_pending_tray_anchor;
    std::optional<TrayAnchor> m_secondary_tray_anchor;
    ULONGLONG m_next_tray_query{};
    int m_last_tray_left{};
    bool m_used_secondary_anchor{};
    int m_last_start_pos{};

    // 通过 CTaskBarDlg 继承
    void CheckTaskbarOnTopOrBottom() override;

};

