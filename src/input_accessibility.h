#pragma once

#include <windows.h>
#include <oleacc.h>

class InputAccessibleName {
public:
    InputAccessibleName() = default;
    InputAccessibleName(const InputAccessibleName&) = delete;
    InputAccessibleName& operator=(const InputAccessibleName&) = delete;
    ~InputAccessibleName() { clear(); }

    bool attach(HWND edit) {
        constexpr wchar_t name[] = L"待办内容";
        const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        initialized_ = SUCCEEDED(init);
        if ((initialized_ || init == RPC_E_CHANGED_MODE) &&
            SUCCEEDED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_IAccPropServices, reinterpret_cast<void**>(&services_))) &&
            SUCCEEDED(services_->SetHwndPropStr(edit, OBJID_CLIENT, CHILDID_SELF, PROPID_ACC_NAME, name))) {
            edit_ = edit;
            return true;
        }
        clear();

        // Some MSAA implementations lack dynamic annotation. The native edit
        // proxy also recognizes the preceding static text in the dialog order.
        HWND previous = GetWindow(edit, GW_HWNDPREV);
        HWND label = CreateWindowExW(0, L"STATIC", name, WS_CHILD | WS_VISIBLE | SS_NOPREFIX, 0, 0, 0, 0,
                                     GetParent(edit), nullptr, GetModuleHandleW(nullptr), nullptr);
        return label && SetWindowPos(label, previous, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    }

    void clear() {
        if (services_) {
            if (edit_) services_->ClearHwndProps(edit_, OBJID_CLIENT, CHILDID_SELF, &PROPID_ACC_NAME, 1);
            services_->Release();
            services_ = nullptr;
            edit_ = nullptr;
        }
        if (initialized_) {
            initialized_ = false;
            CoUninitialize();
        }
    }

private:
    IAccPropServices* services_{};
    HWND edit_{};
    bool initialized_{};
};
