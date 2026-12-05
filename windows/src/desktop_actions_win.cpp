#include "desktop_actions_win.hpp"

#include <uiautomation.h>
#include <algorithm>
#include <chrono>
#include <set>
#include <vector>

namespace premote {
namespace {
template<class T> struct Ref {
    T* p = nullptr;
    ~Ref() { if (p) p->Release(); }
    T** put() { return &p; }
    T* operator->() const { return p; }
};

struct Automation {
    HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Ref<IUIAutomation> api;
    Automation() {
        CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                         IID_IUIAutomation, reinterpret_cast<void**>(api.put()));
        if (api.p) {
            Ref<IUIAutomation2> timed;
            if (SUCCEEDED(api->QueryInterface(IID_IUIAutomation2, reinterpret_cast<void**>(timed.put())))) {
                timed->put_ConnectionTimeout(500);
                timed->put_TransactionTimeout(500);
            }
        }
    }
    ~Automation() {
        if (api.p) { api.p->Release(); api.p = nullptr; }
        if (SUCCEEDED(initialized)) CoUninitialize();
    }
};

bool same_element(IUIAutomation* api, IUIAutomationElement* a, IUIAutomationElement* b) {
    BOOL equal = FALSE;
    return SUCCEEDED(api->CompareElements(a, b, &equal)) && equal;
}

// Search one window, avoiding nested web documents and editable conversation
// text. Exact accessible names and uniqueness are required before invoking.
IUIAutomationElement* unique_control(Automation& ui, HWND window, CONTROLTYPEID wanted,
                                     const std::set<std::wstring>& names,
                                     const std::function<bool()>& valid) {
    if (!ui.api.p) return nullptr;
    Ref<IUIAutomationElement> root;
    Ref<IUIAutomationTreeWalker> walker;
    if (FAILED(ui.api->ElementFromHandle(window, root.put())) ||
        FAILED(ui.api->get_ControlViewWalker(walker.put()))) return nullptr;
    std::vector<IUIAutomationElement*> nodes;
    struct Cleanup { std::vector<IUIAutomationElement*>& nodes; ~Cleanup() { for (auto* n : nodes) n->Release(); } } cleanup{nodes};
    root->AddRef(); nodes.push_back(root.p);
    IUIAutomationElement* match = nullptr;
    bool document_seen = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
    for (size_t i = 0; i < nodes.size() && i < 900; ++i) {
        if (!valid() || std::chrono::steady_clock::now() > deadline) { if (match) match->Release(); return nullptr; }
        auto* node = nodes[i];
        CONTROLTYPEID type = 0;
        if (FAILED(node->get_CurrentControlType(&type))) continue;
        if (type == UIA_DocumentControlTypeId) {
            if (document_seen) continue;
            document_seen = true;
        }
        if (type == wanted) {
            BSTR name = nullptr;
            BOOL enabled = FALSE, offscreen = TRUE;
            node->get_CurrentIsEnabled(&enabled);
            node->get_CurrentIsOffscreen(&offscreen);
            if (SUCCEEDED(node->get_CurrentName(&name)) && name) {
                bool found = enabled && !offscreen && names.contains(std::wstring(name, SysStringLen(name)));
                SysFreeString(name);
                if (found) {
                    if (match) { match->Release(); return nullptr; }
                    match = node; match->AddRef();
                }
            }
        }
        if (type == UIA_EditControlTypeId || type == UIA_TextControlTypeId) continue;
        IUIAutomationElement* child = nullptr;
        if (FAILED(walker->GetFirstChildElement(node, &child))) continue;
        for (int sibling = 0; child && sibling < 100 && nodes.size() < 900; ++sibling) {
            nodes.push_back(child);
            IUIAutomationElement* next = nullptr;
            walker->GetNextSiblingElement(child, &next);
            child = next;
        }
        if (child) child->Release();
    }
    return match;
}

bool invoke(IUIAutomationElement* element) {
    Ref<IUIAutomationInvokePattern> press;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_InvokePatternId, IID_IUIAutomationInvokePattern,
                                               reinterpret_cast<void**>(press.put())))) {
        return SUCCEEDED(press->Invoke());
    }
    Ref<IUIAutomationExpandCollapsePattern> menu;
    return SUCCEEDED(element->GetCurrentPatternAs(UIA_ExpandCollapsePatternId,
        IID_IUIAutomationExpandCollapsePattern, reinterpret_cast<void**>(menu.put()))) && SUCCEEDED(menu->Expand());
}

bool foreground_is_target_or_menu(const std::shared_ptr<CodexWindowWin>& target) {
    HWND foreground = GetForegroundWindow();
    if (foreground == target->hwnd()) return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(foreground, &pid);
    return pid == target->pid() && GetAncestor(foreground, GA_ROOTOWNER) == target->hwnd();
}

IUIAutomationElement* hide_menu_item(Automation& ui, const std::shared_ptr<CodexWindowWin>& target,
                                    const std::function<bool()>& valid) {
    std::vector<HWND> windows{target->hwnd()};
    struct Context { HWND owner; DWORD pid; std::vector<HWND>* windows; } context{target->hwnd(), target->pid(), &windows};
    EnumWindows([](HWND window, LPARAM raw) -> BOOL {
        auto& c = *reinterpret_cast<Context*>(raw);
        DWORD pid = 0; GetWindowThreadProcessId(window, &pid);
        if (window != c.owner && pid == c.pid && IsWindowVisible(window) &&
            GetAncestor(window, GA_ROOTOWNER) == c.owner) c.windows->push_back(window);
        return c.windows->size() < 12;
    }, reinterpret_cast<LPARAM>(&context));
    IUIAutomationElement* found = nullptr;
    for (HWND window : windows) {
        auto* item = unique_control(ui, window, UIA_MenuItemControlTypeId,
            {L"Hide for this chat", L"在此聊天中隐藏", L"在此聊天中隱藏", L"隐藏此聊天的画中画", L"对此聊天隐藏", L"對此聊天隱藏"}, valid);
        if (item) {
            if (found) { item->Release(); found->Release(); return nullptr; }
            found = item;
        }
    }
    return found;
}

bool chord(const std::shared_ptr<CodexWindowWin>& target, WORD key,
           const std::function<bool()>& valid, std::string& error) {
    if (!valid() || !target->accepts_keyboard()) return false;
    for (int modifier : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN}) {
        if (GetAsyncKeyState(modifier) & 0x8000) {
            error = "电脑上的修饰键正在使用，请松开后重试"; return false;
        }
    }
    INPUT events[6]{};
    WORD keys[6] = {VK_CONTROL, VK_SHIFT, key, key, VK_SHIFT, VK_CONTROL};
    for (int i = 0; i < 6; ++i) {
        events[i].type = INPUT_KEYBOARD;
        events[i].ki.wVk = keys[i];
        if (i >= 3) events[i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    if (!valid() || !target->accepts_keyboard()) return false;
    UINT delivered = SendInput(6, events, sizeof(INPUT));
    if (delivered != 6) {
        // Always release our modifiers if Windows rejected part of the chord.
        SendInput(3, events + 3, sizeof(INPUT));
        error = "Windows 阻止了快捷键，请让 Codex 与 PRemote 以相同的普通用户权限运行";
    }
    return delivered == 6;
}
} // namespace

bool DesktopActionsWin::focused_editor(HWND window) {
    Automation ui;
    if (!ui.api.p || GetForegroundWindow() != window || !DesktopWin::unlocked()) return false;
    Ref<IUIAutomationElement> root, focus;
    Ref<IUIAutomationTreeWalker> walker;
    if (FAILED(ui.api->ElementFromHandle(window, root.put())) || FAILED(ui.api->GetFocusedElement(focus.put())) ||
        FAILED(ui.api->get_RawViewWalker(walker.put()))) return false;
    BOOL password = TRUE, enabled = FALSE;
    CONTROLTYPEID type = 0;
    focus->get_CurrentIsPassword(&password);
    focus->get_CurrentIsEnabled(&enabled);
    focus->get_CurrentControlType(&type);
    if (password || !enabled) return false;
    bool editable = type == UIA_EditControlTypeId;
    Ref<IUIAutomationValuePattern> value;
    if (SUCCEEDED(focus->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                             reinterpret_cast<void**>(value.put())))) {
        BOOL readonly = TRUE;
        if (SUCCEEDED(value->get_CurrentIsReadOnly(&readonly))) editable = !readonly;
    }
    if (!editable && type == UIA_DocumentControlTypeId) {
        // Chromium contenteditable composers can expose TextEdit instead of
        // ValuePattern. A document name alone never authorizes keyboard input.
        VARIANT text_edit{};
        if (SUCCEEDED(focus->GetCurrentPropertyValue(UIA_IsTextEditPatternAvailablePropertyId, &text_edit))) {
            editable = text_edit.vt == VT_BOOL && text_edit.boolVal == VARIANT_TRUE;
        }
        VariantClear(&text_edit);
    }
    if (!editable) return false;
    IUIAutomationElement* current = focus.p;
    current->AddRef();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    for (int i = 0; current && i < 64 && std::chrono::steady_clock::now() < deadline; ++i) {
        bool belongs = same_element(ui.api.p, root.p, current);
        IUIAutomationElement* parent = nullptr;
        if (!belongs) walker->GetParentElement(current, &parent);
        current->Release(); current = parent;
        if (belongs) return GetForegroundWindow() == window && DesktopWin::unlocked();
    }
    if (current) current->Release();
    return false;
}

bool DesktopActionsWin::shortcut(const std::shared_ptr<CodexWindowWin>& target,
                                 const std::string& name, const std::function<bool()>& valid,
                                 std::string& error) {
    if (!target || !valid() || !DesktopWin::unlocked() || !target->bring_forward(valid, error)) return false;
    if (name == "toggle-tabs") return chord(target, 'B', valid, error);
    if (name == "toggle-sidebar") return chord(target, 'S', valid, error);
    if (name != "hide-picture-in-picture" && name != "close-floating-window") return false;
    Automation ui;
    Ref<IUIAutomationElement> button;
    button.p = unique_control(ui, target->hwnd(), UIA_ButtonControlTypeId,
        {L"Hide Picture in Picture", L"Hide Picture-in-Picture", L"隐藏画中画", L"隐藏画中画窗口", L"隱藏子母畫面", L"隱藏畫中畫"}, valid);
    if (!button.p || !valid() || !target->accepts_keyboard() || !invoke(button.p)) {
        error = "请打开正在使用电脑的 Codex 聊天，再点隐藏画中画"; return false;
    }
    for (int i = 0; i < 8 && valid() && foreground_is_target_or_menu(target); ++i) {
        Sleep(65);
        Ref<IUIAutomationElement> item;
        item.p = hide_menu_item(ui, target, valid);
        if (item.p && valid() && foreground_is_target_or_menu(target) && invoke(item.p)) return true;
    }
    error = "请在 Codex 的画中画菜单中选择隐藏";
    return false;
}

bool DesktopActionsWin::wake_display() {
    // Wakes the display only. Windows sign-in and Secure Desktop remain local.
    bool requested = SetThreadExecutionState(ES_DISPLAY_REQUIRED) != 0;
    PostMessageW(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER, -1);
    return requested;
}
} // namespace premote
