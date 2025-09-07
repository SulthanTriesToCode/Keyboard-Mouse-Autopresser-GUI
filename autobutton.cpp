#include <iostream>
#include <atomic>
#include <thread>
#include <Windows.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <sstream>

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "User32.lib")

// Fast key lookup optimization
std::unordered_map<UINT, size_t> keyBindingLookup; // vk -> index in keyBindings vector

// Struct to hold key binding information
struct KeyBinding {
    UINT virtualKey;
    std::string keyName;
    std::atomic<bool> isPressed;
    
    KeyBinding(UINT vk, const std::string& name) : virtualKey(vk), keyName(name), isPressed(false) {}
};

// Global state - optimized memory ordering
std::atomic<bool> autoclicker_enabled{ false };
std::atomic<bool> running{ true };
std::vector<std::unique_ptr<KeyBinding>> keyBindings;
std::atomic<UINT> enableDisableKey{ 0 }; // 0 means no key bound
std::atomic<DWORD> clickIntervalMs{ 85 };

// Performance optimization: Cache for reduced lookups
thread_local UINT cached_toggle_key = 0;
thread_local bool toggle_key_cached = false;

// GUI handles
HWND g_hMainDlg = NULL;
HWND g_hKeyList = NULL;
HWND g_hKeyInput = NULL;
HWND g_hAddButton = NULL;
HWND g_hRemoveButton = NULL;
HWND g_hToggleKeyInput = NULL;
HWND g_hSetToggleButton = NULL;
HWND g_hIntervalEdit = NULL;
HWND g_hIntervalSpin = NULL;
HWND g_hStatusText = NULL;

// Dialog control IDs
#define IDC_KEYLIST         1001
#define IDC_KEYINPUT        1002
#define IDC_ADDBUTTON       1003
#define IDC_REMOVEBUTTON    1004
#define IDC_TOGGLEKEYINPUT  1005
#define IDC_SETTOGGLEBUTTON 1006
#define IDC_INTERVALEDIT    1007
#define IDC_INTERVALSPIN    1008
#define IDC_STATUSTEXT      1009
#define IDC_CAPTURETEXT     1010
#define IDC_CANCELCAPTURE   1011

// Key capture dialog state
HWND g_hCaptureDialog = NULL;
bool g_capturingForToggle = false;
UINT g_capturedKey = 0;
bool g_keyWasCaptured = false;
bool g_waitingForConfirmation = false;

// Tooltip UI state
HWND g_hTooltip = NULL;
TOOLINFOW g_toolInfo = {};
std::wstring g_tipText;

// Helper function to convert virtual key to string
std::string VirtualKeyToString(UINT vk) {
    switch (vk) {
        case VK_LBUTTON: return "Left Mouse";
        case VK_RBUTTON: return "Right Mouse";
        case VK_MBUTTON: return "Middle Mouse";
        case VK_XBUTTON1: return "Mouse Button 4";
        case VK_XBUTTON2: return "Mouse Button 5";
        case VK_SPACE: return "Space";
        case VK_RETURN: return "Enter";
        case VK_SHIFT: return "Shift";
        case VK_CONTROL: return "Ctrl";
        case VK_MENU: return "Alt";
        case VK_ESCAPE: return "Esc";
        case VK_TAB: return "Tab";
        case VK_BACK: return "Backspace";
        case VK_DELETE: return "Delete";
        case VK_INSERT: return "Insert";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "Page Up";
        case VK_NEXT: return "Page Down";
        case VK_UP: return "Up Arrow";
        case VK_DOWN: return "Down Arrow";
        case VK_LEFT: return "Left Arrow";
        case VK_RIGHT: return "Right Arrow";
        default:
            if (vk >= VK_F1 && vk <= VK_F24) {
                return "F" + std::to_string(vk - VK_F1 + 1);
            }
            if (vk >= '0' && vk <= '9') {
                return std::string(1, (char)vk);
            }
            if (vk >= 'A' && vk <= 'Z') {
                return std::string(1, (char)vk);
            }
            return "Key " + std::to_string(vk);
    }
}

// Helper function to update the status text - optimized
void UpdateStatusText() {
    if (!g_hStatusText) return;
    
    // Cache values to avoid multiple atomic reads
    bool enabled = autoclicker_enabled.load(std::memory_order_relaxed);
    UINT toggleKey = enableDisableKey.load(std::memory_order_relaxed);
    size_t bindingCount = keyBindings.size();
    
    std::string status = "Program: ";
    status += enabled ? "ENABLED" : "DISABLED";
    
    if (toggleKey != 0) {
        status += " | Toggle Key: " + VirtualKeyToString(toggleKey);
    } else {
        status += " | Toggle Key: (none)";
    }
    
    status += " | Active Bindings: " + std::to_string(bindingCount);
    
    SetWindowTextA(g_hStatusText, status.c_str());
}

// Optimized tooltip management with reduced overhead
void EnsureTooltipCreated() {
    if (g_hTooltip) return;
    
    // Quick check to avoid expensive calls
    static bool initialization_attempted = false;
    if (initialization_attempted && !g_hTooltip) return;
    initialization_attempted = true;
    
    INITCOMMONCONTROLSEX icc{ sizeof(INITCOMMONCONTROLSEX), ICC_WIN95_CLASSES };
    InitCommonControlsEx(&icc);
    HWND hwndOwner = g_hMainDlg ? g_hMainDlg : GetConsoleWindow();
    g_hTooltip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                                 TOOLTIPS_CLASSW, L"",
                                 WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                 CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                 hwndOwner, NULL, GetModuleHandle(NULL), NULL);
    if (!g_hTooltip) return;
    SetWindowPos(g_hTooltip, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    ZeroMemory(&g_toolInfo, sizeof(g_toolInfo));
    g_toolInfo.cbSize = sizeof(g_toolInfo);
    g_toolInfo.uFlags = TTF_TRACK | TTF_ABSOLUTE | TTF_TRANSPARENT;
    g_toolInfo.hwnd = hwndOwner;
    g_toolInfo.uId = 1;
    g_toolInfo.lpszText = LPWSTR(L"");
    SendMessageW(g_hTooltip, TTM_ADDTOOLW, 0, (LPARAM)&g_toolInfo);

    // Show immediately, short autopop
    SendMessageW(g_hTooltip, TTM_SETDELAYTIME, TTDT_INITIAL, 0);
    SendMessageW(g_hTooltip, TTM_SETDELAYTIME, TTDT_RESHOW, 0);
    SendMessageW(g_hTooltip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 500);
    SendMessageW(g_hTooltip, TTM_SETMAXTIPWIDTH, 0, 300);
}

// Optimized tooltip display - deferred to avoid hook delay
void ShowStatusTipDeferred(bool enabled) {
    // Post a message to show tooltip asynchronously to avoid delaying the hook
    if (g_hMainDlg) {
        PostMessage(g_hMainDlg, WM_USER + 2, enabled ? 1 : 0, 0);
    }
}

void ShowStatusTip(const wchar_t* text) {
    EnsureTooltipCreated();
    if (!g_hTooltip) return;
    g_tipText = text;
    g_toolInfo.lpszText = const_cast<wchar_t*>(g_tipText.c_str());
    SendMessageW(g_hTooltip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&g_toolInfo);

    POINT pt; GetCursorPos(&pt);
    // Offset a bit so it doesn't sit directly under the cursor
    const int offsetX = 12, offsetY = 20;
    SendMessageW(g_hTooltip, TTM_TRACKPOSITION, 0, (LPARAM)MAKELONG(pt.x + offsetX, pt.y + offsetY));
    SendMessageW(g_hTooltip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&g_toolInfo);
}

// Optimized audio feedback - run asynchronously to avoid blocking
void PlayToggleSoundAsync(bool enabled) {
    // Create a detached thread to play sound without blocking
    std::thread([enabled]() {
        DWORD freq = enabled ? 600 : 200; // Hz
        DWORD dur = 120;                   // milliseconds
        if (!Beep(freq, dur)) {
            // Fallback to system beep if Beep fails
            MessageBeep(MB_OK);
        }
    }).detach();
}

// Function to send a key press - optimized for speed
void SendKeyPress(UINT vk) {
    INPUT inputs[2] = {}; // Pre-zero the structure
    
    if (vk == VK_LBUTTON) {
        // Special case for left mouse button
        inputs[0].type = INPUT_MOUSE;
        inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        inputs[1].type = INPUT_MOUSE;
        inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    } else if (vk == VK_RBUTTON) {
        // Right mouse button
        inputs[0].type = INPUT_MOUSE;
        inputs[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
        inputs[1].type = INPUT_MOUSE;
        inputs[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    } else if (vk == VK_MBUTTON) {
        // Middle mouse button
        inputs[0].type = INPUT_MOUSE;
        inputs[0].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
        inputs[1].type = INPUT_MOUSE;
        inputs[1].mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
    } else if (vk == VK_XBUTTON1) {
        // Mouse button 4 (XButton1)
        inputs[0].type = INPUT_MOUSE;
        inputs[0].mi.dwFlags = MOUSEEVENTF_XDOWN;
        inputs[0].mi.mouseData = XBUTTON1;
        inputs[1].type = INPUT_MOUSE;
        inputs[1].mi.dwFlags = MOUSEEVENTF_XUP;
        inputs[1].mi.mouseData = XBUTTON1;
    } else if (vk == VK_XBUTTON2) {
        // Mouse button 5 (XButton2)
        inputs[0].type = INPUT_MOUSE;
        inputs[0].mi.dwFlags = MOUSEEVENTF_XDOWN;
        inputs[0].mi.mouseData = XBUTTON2;
        inputs[1].type = INPUT_MOUSE;
        inputs[1].mi.dwFlags = MOUSEEVENTF_XUP;
        inputs[1].mi.mouseData = XBUTTON2;
    } else {
        // Regular keyboard input - handle extended keys properly
        DWORD keyFlags = 0;
        
        // Check if this is an extended key that needs the KEYEVENTF_EXTENDEDKEY flag
        switch (vk) {
            case VK_UP:
            case VK_DOWN:
            case VK_LEFT:
            case VK_RIGHT:
            case VK_HOME:
            case VK_END:
            case VK_PRIOR: // Page Up
            case VK_NEXT:  // Page Down
            case VK_INSERT:
            case VK_DELETE:
            case VK_LWIN:
            case VK_RWIN:
            case VK_APPS:
            case VK_RCONTROL:
            case VK_RMENU:
            case VK_NUMLOCK:
            case VK_PAUSE:
            case VK_SNAPSHOT: // Print Screen
                keyFlags = KEYEVENTF_EXTENDEDKEY;
                break;
        }
        
        inputs[0].type = INPUT_KEYBOARD;
        inputs[0].ki.wVk = vk;
        inputs[0].ki.dwFlags = keyFlags;
        inputs[0].ki.wScan = MapVirtualKey(vk, MAPVK_VK_TO_VSC); // Get the scan code
        
        inputs[1].type = INPUT_KEYBOARD;
        inputs[1].ki.wVk = vk;
        inputs[1].ki.dwFlags = keyFlags | KEYEVENTF_KEYUP;
        inputs[1].ki.wScan = MapVirtualKey(vk, MAPVK_VK_TO_VSC); // Get the scan code
    }
    
    ::SendInput(2, inputs, sizeof(INPUT));
}

// Background worker thread that performs key spamming when enabled - optimized
void KeyWorker() {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    
    // Cache values to reduce atomic operations
    DWORD lastInterval = clickIntervalMs.load(std::memory_order_relaxed);
    bool lastEnabled = false;
    
    while (running.load(std::memory_order_relaxed)) {
        bool anyKeyPressed = false;
        
        // Check if enabled state changed
        bool currentEnabled = autoclicker_enabled.load(std::memory_order_relaxed);
        if (currentEnabled != lastEnabled) {
            lastEnabled = currentEnabled;
            // Could add state change logic here if needed
        }
        
        if (currentEnabled) {
            // Update interval only when enabled to reduce overhead
            DWORD currentInterval = clickIntervalMs.load(std::memory_order_relaxed);
            if (currentInterval != lastInterval) {
                lastInterval = currentInterval;
            }
            
            // Check all key bindings and spam the pressed ones
            for (auto& binding : keyBindings) {
                if (binding->isPressed.load(std::memory_order_relaxed)) {
                    SendKeyPress(binding->virtualKey);
                    anyKeyPressed = true;
                }
            }
        }
        
        if (anyKeyPressed) {
            ::Sleep(lastInterval);
        } else {
            ::Sleep(currentEnabled ? 10 : 50); // Longer sleep when disabled to save CPU
        }
    }
}

// Low-level keyboard hook procedure - OPTIMIZED FOR SPEED
LRESULT CALLBACK KeyboardHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    // Fast path: immediately pass through if not handling this message
    if (nCode != HC_ACTION) {
        return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    KBDLLHOOKSTRUCT* pKeyStruct = (KBDLLHOOKSTRUCT*)lParam;
    
    // Fast path: ignore injected events to avoid recursion
    if (pKeyStruct->flags & LLKHF_INJECTED) {
        return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    UINT vk = pKeyStruct->vkCode;
    bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    
    // If we're capturing a key, handle the two-press system
    if (g_hCaptureDialog && isKeyDown) {
        // Don't capture Escape key - use it to cancel instead
        if (vk == VK_ESCAPE) {
            // Cancel the capture process
            g_capturedKey = 0;
            g_keyWasCaptured = false; // Set to false to ensure proper cancellation
            g_waitingForConfirmation = false;
            
            // Special case: For toggle key capture, pressing Escape should reset to "no toggle key"
            // We accomplish this by returning 0, which SetToggleKey will use to disable the toggle key
            if (g_capturingForToggle) {
                g_keyWasCaptured = true; // Allow 0 to be returned for toggle key reset
            }
            
            PostMessage(g_hCaptureDialog, WM_CLOSE, 0, 0);
            return CallNextHookEx(NULL, nCode, wParam, lParam);
        }
        
        if (!g_waitingForConfirmation) {
            // First press - show what key was captured
            g_capturedKey = vk;
            g_keyWasCaptured = true;
            g_waitingForConfirmation = true;
            
            std::string capturedText = "Key captured: " + VirtualKeyToString(vk) + "\n\nPress the same key again to confirm binding\nPress ESC to cancel";
            SetDlgItemTextA(g_hCaptureDialog, IDC_CAPTURETEXT, capturedText.c_str());
        } else {
            // Second press - check if it's the same key
            if (vk == g_capturedKey) {
                // Same key pressed twice - confirm binding
                PostMessage(g_hCaptureDialog, WM_CLOSE, 0, 0);
            } else {
                // Different key - restart the process
                g_capturedKey = vk;
                g_keyWasCaptured = true;
                
                std::string capturedText = "Key captured: " + VirtualKeyToString(vk) + "\n\nPress the same key again to confirm binding\nPress ESC to cancel";
                SetDlgItemTextA(g_hCaptureDialog, IDC_CAPTURETEXT, capturedText.c_str());
            }
        }
        
        return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    // CRITICAL PERFORMANCE PATH: Minimize work here
    
    // Check if this is the enable/disable toggle key - FAST CHECK
    UINT toggleKey = enableDisableKey.load(std::memory_order_relaxed);
    if (toggleKey != 0 && vk == toggleKey) {
        if (isKeyDown) {
            bool newState = !autoclicker_enabled.load(std::memory_order_relaxed);
            autoclicker_enabled.store(newState, std::memory_order_relaxed);
            
            // Defer all non-critical work to avoid delaying the hook
            PlayToggleSoundAsync(newState);
            ShowStatusTipDeferred(newState);
            
            // Update GUI status if available (async)
            if (g_hMainDlg) {
                PostMessage(g_hMainDlg, WM_USER + 1, 0, 0);
            }
        }
        
        // MUTE THE TOGGLE KEY: Block this key from being passed through to other applications
        return 1; // Return 1 to block the key event
    }
    
    // Check if this key is in our bindings - O(1) HASH MAP LOOKUP
    if (!keyBindings.empty()) {
        auto it = keyBindingLookup.find(vk);
        if (it != keyBindingLookup.end()) {
            size_t index = it->second;
            if (index < keyBindings.size()) { // Safety check
                if (isKeyDown) {
                    keyBindings[index]->isPressed.store(true, std::memory_order_relaxed);
                } else if (isKeyUp) {
                    keyBindings[index]->isPressed.store(false, std::memory_order_relaxed);
                }
            }
        }
    }
    
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

// Mouse hook for mouse button bindings - OPTIMIZED FOR SPEED
LRESULT CALLBACK MouseHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    // Fast path: immediately pass through if not handling this message
    if (nCode != HC_ACTION) {
        return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    MSLLHOOKSTRUCT* pMouseStruct = (MSLLHOOKSTRUCT*)lParam;
    
    // Fast path: ignore injected events
    if (pMouseStruct->flags & LLMHF_INJECTED) {
        return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    UINT vk = 0;
    bool isPressed = false;
    
    // Optimized switch for better branch prediction
    switch (wParam) {
        case WM_LBUTTONDOWN:
            vk = VK_LBUTTON;
            isPressed = true;
            break;
        case WM_LBUTTONUP:
            vk = VK_LBUTTON;
            break;
        case WM_RBUTTONDOWN:
            vk = VK_RBUTTON;
            isPressed = true;
            break;
        case WM_RBUTTONUP:
            vk = VK_RBUTTON;
            break;
        case WM_MBUTTONDOWN:
            vk = VK_MBUTTON;
            isPressed = true;
            break;
        case WM_MBUTTONUP:
            vk = VK_MBUTTON;
            break;
        case WM_XBUTTONDOWN:
            // Handle XButton1 and XButton2 - check mouseData field
            if (HIWORD(pMouseStruct->mouseData) == XBUTTON1) {
                vk = VK_XBUTTON1;
            } else if (HIWORD(pMouseStruct->mouseData) == XBUTTON2) {
                vk = VK_XBUTTON2;
            }
            isPressed = true;
            break;
        case WM_XBUTTONUP:
            // Handle XButton1 and XButton2 - check mouseData field
            if (HIWORD(pMouseStruct->mouseData) == XBUTTON1) {
                vk = VK_XBUTTON1;
            } else if (HIWORD(pMouseStruct->mouseData) == XBUTTON2) {
                vk = VK_XBUTTON2;
            }
            break;
        default:
            // No mouse button event of interest, exit quickly
            return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    // Fast path: if vk is still 0, nothing to process
    if (vk == 0) {
        return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    // If we're capturing a key, handle the two-press system for mouse buttons
    if (g_hCaptureDialog && isPressed) {
        if (!g_waitingForConfirmation) {
            // First press - show what mouse button was captured
            g_capturedKey = vk;
            g_keyWasCaptured = true;
            g_waitingForConfirmation = true;
            
            std::string capturedText = "Key captured: " + VirtualKeyToString(vk) + "\n\nPress the same button again to confirm binding\nPress ESC to cancel";
            SetDlgItemTextA(g_hCaptureDialog, IDC_CAPTURETEXT, capturedText.c_str());
        } else {
            // Second press - check if it's the same button
            if (vk == g_capturedKey) {
                // Same button pressed twice - confirm binding
                PostMessage(g_hCaptureDialog, WM_CLOSE, 0, 0);
            } else {
                // Different button - restart the process
                g_capturedKey = vk;
                g_keyWasCaptured = true;
                
                std::string capturedText = "Key captured: " + VirtualKeyToString(vk) + "\n\nPress the same button again to confirm binding\nPress ESC to cancel";
                SetDlgItemTextA(g_hCaptureDialog, IDC_CAPTURETEXT, capturedText.c_str());
            }
        }
        
        return CallNextHookEx(NULL, nCode, wParam, lParam);
    }
    
    // CRITICAL PERFORMANCE PATH: Check toggle key - FAST CHECK
    UINT toggleKey = enableDisableKey.load(std::memory_order_relaxed);
    if (toggleKey != 0 && vk == toggleKey && isPressed) {
        bool newState = !autoclicker_enabled.load(std::memory_order_relaxed);
        autoclicker_enabled.store(newState, std::memory_order_relaxed);
        
        // Defer all non-critical work to avoid delaying the hook
        PlayToggleSoundAsync(newState);
        ShowStatusTipDeferred(newState);
        
        // Update GUI status if available (async)
        if (g_hMainDlg) {
            PostMessage(g_hMainDlg, WM_USER + 1, 0, 0);
        }
        // NOTE: We do NOT block the mouse event. We let it pass through so that
        // the user can still click on windows to focus them, etc.
        // The toggle action happens, and the click also goes through.
    }
    
    // Check if this mouse button is in our bindings - O(1) HASH MAP LOOKUP
    if (!keyBindings.empty()) {
        auto it = keyBindingLookup.find(vk);
        if (it != keyBindingLookup.end()) {
            size_t index = it->second;
            if (index < keyBindings.size()) { // Safety check
                keyBindings[index]->isPressed.store(isPressed, std::memory_order_relaxed);
            }
        }
    }
    
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

// Helper functions for key binding management - optimized with hash map
void AddKeyBinding(UINT vk) {
    // Check if key is already bound using hash map
    if (keyBindingLookup.find(vk) != keyBindingLookup.end()) {
        return; // Already exists
    }
    
    // Add new binding
    size_t index = keyBindings.size();
    keyBindings.push_back(std::make_unique<KeyBinding>(vk, VirtualKeyToString(vk)));
    keyBindingLookup[vk] = index; // Add to lookup map
    
    // Update list control if GUI is available
    if (g_hKeyList) {
        std::string itemText = VirtualKeyToString(vk);
        SendMessageA(g_hKeyList, LB_ADDSTRING, 0, (LPARAM)itemText.c_str());
    }
    
    UpdateStatusText();
}

void RemoveSelectedKeyBinding() {
    if (!g_hKeyList) return;
    
    int selected = SendMessage(g_hKeyList, LB_GETCURSEL, 0, 0);
    if (selected == LB_ERR) return;
    
    if (selected >= 0 && selected < (int)keyBindings.size()) {
        UINT vk = keyBindings[selected]->virtualKey;
        
        // Remove from hash map
        keyBindingLookup.erase(vk);
        
        // Remove from vector
        keyBindings.erase(keyBindings.begin() + selected);
        
        // Rebuild hash map indices since vector indices changed
        keyBindingLookup.clear();
        for (size_t i = 0; i < keyBindings.size(); ++i) {
            keyBindingLookup[keyBindings[i]->virtualKey] = i;
        }
        
        SendMessage(g_hKeyList, LB_DELETESTRING, selected, 0);
        UpdateStatusText();
    }
}

void SetToggleKey(UINT vk) {
    enableDisableKey.store(vk, std::memory_order_relaxed);
    UpdateStatusText();
}

// Key capture dialog procedure
LRESULT CALLBACK CaptureDialogProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case WM_INITDIALOG:
        {
            g_hCaptureDialog = hDlg;
            
            // Center the dialog on the parent window
            RECT parentRect, dialogRect;
            GetWindowRect(g_hMainDlg, &parentRect);
            GetWindowRect(hDlg, &dialogRect);
            
            int x = parentRect.left + (parentRect.right - parentRect.left - (dialogRect.right - dialogRect.left)) / 2;
            int y = parentRect.top + (parentRect.bottom - parentRect.top - (dialogRect.bottom - dialogRect.top)) / 2;
            
            SetWindowPos(hDlg, HWND_TOP, x, y, 0, 0, SWP_NOSIZE);
            
            // Set initial text
            const char* text = g_capturingForToggle ? 
                "Press any key or mouse button to set as toggle key...\n\nPress ESC to reset to no toggle key" :
                "Press any key or mouse button to add as binding...\n\nPress ESC to cancel";
            SetDlgItemTextA(hDlg, IDC_CAPTURETEXT, text);
            
            return TRUE;
        }
        
    case WM_CLOSE:
        // Clean up and close the dialog
        g_hCaptureDialog = NULL;
        DestroyWindow(hDlg);
        return TRUE;
    }
    return DefWindowProc(hDlg, message, wParam, lParam);
}

// Create and show the key capture dialog
UINT ShowKeyCaptureDialog(HINSTANCE hInstance, bool forToggle) {
    g_capturingForToggle = forToggle;
    g_capturedKey = 0;
    g_keyWasCaptured = false;
    g_waitingForConfirmation = false;
    
    // Create the capture dialog programmatically - no buttons needed
    HWND hDlg = CreateWindowExA(
        WS_EX_DLGMODALFRAME | WS_EX_TOPMOST,
        "BUTTON", // Using BUTTON as a simple window class
        "Capture Key",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        0, 0, 400, 160, // Made shorter since no buttons
        g_hMainDlg, NULL, hInstance, NULL
    );
    
    if (!hDlg) return 0;
    
    // Override the window procedure
    SetWindowLongPtrA(hDlg, GWLP_WNDPROC, (LONG_PTR)CaptureDialogProc);
    
    // Create only the text control - no buttons
    CreateWindowA("STATIC", "", WS_VISIBLE | WS_CHILD | SS_CENTER,
                  10, 20, 380, 100, hDlg, (HMENU)IDC_CAPTURETEXT, hInstance, NULL);
    
    // Initialize the dialog
    SendMessage(hDlg, WM_INITDIALOG, 0, 0);
    
    // Modal message loop
    MSG msg;
    bool dialogActive = true;
    
    while (dialogActive && GetMessage(&msg, NULL, 0, 0)) {
        // Check if dialog was destroyed
        if (!IsWindow(hDlg) || g_hCaptureDialog == NULL) {
            dialogActive = false;
            break;
        }
        
        if (msg.hwnd == hDlg || IsChild(hDlg, msg.hwnd)) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
                g_keyWasCaptured = false;
                dialogActive = false;
                break;
            }
            
            if (!IsDialogMessage(hDlg, &msg)) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
        } else {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    
    // Make sure dialog is cleaned up
    if (IsWindow(hDlg)) {
        g_hCaptureDialog = NULL;
        DestroyWindow(hDlg);
    }
    
    // Return the captured key if a key was captured and confirmed (dialog closed by double-press)
    return g_keyWasCaptured ? g_capturedKey : 0;
}

// Window procedure for main window
LRESULT CALLBACK MainWindowProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        return 0;
        
    case WM_SIZE:
        {
            // Get new window dimensions
            RECT clientRect;
            GetClientRect(hWnd, &clientRect);
            int width = clientRect.right - clientRect.left;
            int height = clientRect.bottom - clientRect.top;
            
            // Resize controls to fit the new window size
            if (g_hKeyList) {
                SetWindowPos(g_hKeyList, NULL, 10, 35, width - 20, height - 180, SWP_NOZORDER);
            }
            
            // Adjust positions of controls at the bottom
            int yBase = height - 140;
            
            // Add and Remove buttons
            if (g_hAddButton) {
                SetWindowPos(g_hAddButton, NULL, 10, yBase, 120, 25, SWP_NOZORDER);
            }
            if (g_hRemoveButton) {
                SetWindowPos(g_hRemoveButton, NULL, 140, yBase, 120, 25, SWP_NOZORDER);
            }
            
            // Toggle key controls
            yBase += 40;
            HWND hToggleLabel = GetWindow(g_hSetToggleButton, GW_HWNDPREV);
            if (hToggleLabel) {
                SetWindowPos(hToggleLabel, NULL, 10, yBase, 70, 20, SWP_NOZORDER);
            }
            if (g_hSetToggleButton) {
                SetWindowPos(g_hSetToggleButton, NULL, 85, yBase - 2, 120, 25, SWP_NOZORDER);
            }
            
            // Interval controls
            yBase += 35;
            HWND hIntervalLabel = GetWindow(g_hIntervalEdit, GW_HWNDPREV);
            if (hIntervalLabel) {
                SetWindowPos(hIntervalLabel, NULL, 10, yBase, 80, 20, SWP_NOZORDER);
            }
            if (g_hIntervalEdit) {
                SetWindowPos(g_hIntervalEdit, NULL, 95, yBase - 2, 60, 23, SWP_NOZORDER);
            }
            if (g_hIntervalSpin) {
                SetWindowPos(g_hIntervalSpin, NULL, 155, yBase - 2, 20, 23, SWP_NOZORDER);
            }
            
            // Status text
            yBase += 30;
            if (g_hStatusText) {
                SetWindowPos(g_hStatusText, NULL, 10, yBase, width - 20, 40, SWP_NOZORDER);
            }
        }
        return 0;
        
    case WM_GETMINMAXINFO:
        {
            // Set minimum window size
            MINMAXINFO* pMinMax = (MINMAXINFO*)lParam;
            pMinMax->ptMinTrackSize.x = 330;
            pMinMax->ptMinTrackSize.y = 420;
        }
        return 0;
        
    case WM_USER + 1: // Custom message to update status
        UpdateStatusText();
        return 0;
        
    case WM_USER + 2: // Custom message to show tooltip
        {
            bool enabled = (wParam != 0);
            ShowStatusTip(enabled ? L"Enabled" : L"Disabled");
        }
        return 0;
        
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_ADDBUTTON:
            {
                HINSTANCE hInstance = (HINSTANCE)GetWindowLongPtrA(hWnd, GWLP_HINSTANCE);
                UINT capturedKey = ShowKeyCaptureDialog(hInstance, false);
                
                if (capturedKey != 0) {
                    AddKeyBinding(capturedKey);
                }
            }
            return 0;
            
        case IDC_REMOVEBUTTON:
            RemoveSelectedKeyBinding();
            return 0;
            
        case IDC_SETTOGGLEBUTTON:
            {
                HINSTANCE hInstance = (HINSTANCE)GetWindowLongPtrA(hWnd, GWLP_HINSTANCE);
                UINT capturedKey = ShowKeyCaptureDialog(hInstance, true);
                
                // Allow setting toggle key even if it's 0 (reset to no toggle key)
                SetToggleKey(capturedKey);
            }
            return 0;
            
        case IDC_INTERVALEDIT:
            if (HIWORD(wParam) == EN_CHANGE) {
                DWORD newInterval = GetDlgItemInt(hWnd, IDC_INTERVALEDIT, NULL, FALSE);
                if (newInterval >= 10 && newInterval <= 1000) {
                    clickIntervalMs.store(newInterval, std::memory_order_relaxed);
                }
            }
            return 0;
        }
        break;
        
    case WM_CLOSE:
        running.store(false, std::memory_order_relaxed);
        DestroyWindow(hWnd);
        return 0;
        
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hWnd, message, wParam, lParam);
}

// Create the main window programmatically
HWND CreateMainWindow(HINSTANCE hInstance) {
    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_WIN95_CLASSES | ICC_UPDOWN_CLASS;
    InitCommonControlsEx(&icc);
    
    // Register window class
    WNDCLASSEXA wcex = {};
    wcex.cbSize = sizeof(WNDCLASSEXA);
    wcex.style = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc = MainWindowProc;
    wcex.hInstance = hInstance;
    wcex.hCursor = LoadCursor(NULL, IDC_ARROW);
    wcex.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wcex.lpszClassName = "AutoClickerMainWindow";
    
    if (!RegisterClassExA(&wcex)) {
        return NULL;
    }
    
    // Create main window
    HWND hWnd = CreateWindowExA(
        0,
        "AutoClickerMainWindow",
        "AutoClicker Configuration",
        WS_OVERLAPPEDWINDOW,
        100, 100, 330, 420,
        NULL, NULL, hInstance, NULL
    );
    
    if (!hWnd) return NULL;
    
    g_hMainDlg = hWnd;
    
    // Create controls
    // Key bindings label
    CreateWindowA("STATIC", "Key Bindings:", WS_VISIBLE | WS_CHILD,
                  10, 10, 100, 20, hWnd, NULL, hInstance, NULL);
    
    // Key list
    g_hKeyList = CreateWindowA("LISTBOX", "", WS_VISIBLE | WS_CHILD | WS_BORDER | WS_VSCROLL,
                               10, 35, 200, 150, hWnd, (HMENU)IDC_KEYLIST, hInstance, NULL);
    
    // Add key button
    g_hAddButton = CreateWindowA("BUTTON", "Add Key Binding", WS_VISIBLE | WS_CHILD | BS_PUSHBUTTON,
                                 10, 195, 120, 25, hWnd, (HMENU)IDC_ADDBUTTON, hInstance, NULL);
    
    // Remove button
    g_hRemoveButton = CreateWindowA("BUTTON", "Remove Selected", WS_VISIBLE | WS_CHILD | BS_PUSHBUTTON,
                                    140, 195, 120, 25, hWnd, (HMENU)IDC_REMOVEBUTTON, hInstance, NULL);
    
    // Toggle key section
    CreateWindowA("STATIC", "Toggle Key:", WS_VISIBLE | WS_CHILD,
                  10, 235, 70, 20, hWnd, NULL, hInstance, NULL);
    g_hSetToggleButton = CreateWindowA("BUTTON", "Set Toggle Key", WS_VISIBLE | WS_CHILD | BS_PUSHBUTTON,
                                       85, 233, 120, 25, hWnd, (HMENU)IDC_SETTOGGLEBUTTON, hInstance, NULL);
    
    // Interval section
    CreateWindowA("STATIC", "Interval (ms):", WS_VISIBLE | WS_CHILD,
                  10, 270, 80, 20, hWnd, NULL, hInstance, NULL);
    g_hIntervalEdit = CreateWindowA("EDIT", "85", WS_VISIBLE | WS_CHILD | WS_BORDER | ES_NUMBER,
                                    95, 268, 60, 23, hWnd, (HMENU)IDC_INTERVALEDIT, hInstance, NULL);
    g_hIntervalSpin = CreateWindowA("msctls_updown32", "", WS_VISIBLE | WS_CHILD | UDS_SETBUDDYINT | UDS_ALIGNRIGHT,
                                    155, 268, 20, 23, hWnd, (HMENU)IDC_INTERVALSPIN, hInstance, NULL);
    SendMessage(g_hIntervalSpin, UDM_SETBUDDY, (WPARAM)g_hIntervalEdit, 0);
    SendMessage(g_hIntervalSpin, UDM_SETRANGE, 0, MAKELPARAM(1000, 10));
    
    // Status text
    g_hStatusText = CreateWindowA("STATIC", "", WS_VISIBLE | WS_CHILD,
                                  10, 300, 300, 40, hWnd, (HMENU)IDC_STATUSTEXT, hInstance, NULL);
    
    // Initialize interval value
    SetDlgItemInt(hWnd, IDC_INTERVALEDIT, clickIntervalMs.load(), FALSE);
    
    // Update status
    UpdateStatusText();
    
    // Show window
    ShowWindow(hWnd, SW_SHOW);
    UpdateWindow(hWnd);
    
    return hWnd;
}

int main() {
    HINSTANCE hInstance = GetModuleHandle(NULL);
    
    // Set up hooks
    HHOOK hKeyboardHook = SetWindowsHookEx(WH_KEYBOARD_LL, KeyboardHookProc, hInstance, 0);
    HHOOK hMouseHook = SetWindowsHookEx(WH_MOUSE_LL, MouseHookProc, hInstance, 0);
    
    if (!hKeyboardHook || !hMouseHook) {
        MessageBoxA(NULL, "Failed to install input hooks!", "Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    // Create the main window
    HWND hMainWnd = CreateMainWindow(hInstance);
    if (!hMainWnd) {
        MessageBoxA(NULL, "Failed to create main window!", "Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    // Start key worker thread
    std::thread worker(KeyWorker);

    // Main message loop
    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
        
        // Check if window was closed
        if (!IsWindow(hMainWnd)) {
            break;
        }
    }

    // Cleanup
    running.store(false, std::memory_order_relaxed);
    if (worker.joinable()) worker.join();

    UnhookWindowsHookEx(hKeyboardHook);
    UnhookWindowsHookEx(hMouseHook);

    return 0;
}
