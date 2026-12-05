#include "DropTarget.h"
#include <shellapi.h>  // HDROP, DragQueryFileW
#include <shlwapi.h>

// ---- DropSource --------------------------------------------------------
STDMETHODIMP DropSource::QueryInterface(REFIID riid, void** ppv) {
    if (riid == IID_IUnknown || riid == IID_IDropSource) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr; return E_NOINTERFACE;
}
STDMETHODIMP_(ULONG) DropSource::Release() {
    ULONG n = --ref_;
    if (n == 0) delete this;
    return n;
}
STDMETHODIMP DropSource::QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) {
    if (fEscapePressed) return DRAGDROP_S_CANCEL;
    if (!(grfKeyState & MK_LBUTTON)) return DRAGDROP_S_DROP;
    return S_OK;
}
STDMETHODIMP DropSource::GiveFeedback(DWORD) { return DRAGDROP_S_USEDEFAULTCURSORS; }

// ---- DropTarget ---------------------------------------------------------
STDMETHODIMP DropTarget::QueryInterface(REFIID riid, void** ppv) {
    if (riid == IID_IUnknown || riid == IID_IDropTarget) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr; return E_NOINTERFACE;
}
STDMETHODIMP_(ULONG) DropTarget::Release() {
    ULONG n = --ref_;
    if (n == 0) delete this;
    return n;
}

bool DropTarget::HasFiles(IDataObject* obj) {
    FORMATETC fmt{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    return obj->QueryGetData(&fmt) == S_OK;
}

std::vector<std::wstring> DropTarget::ExtractPaths(IDataObject* obj) {
    std::vector<std::wstring> out;
    FORMATETC fmt{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium;
    if (obj->GetData(&fmt, &medium) != S_OK) return out;
    HDROP hdrop = (HDROP)medium.hGlobal;
    UINT n = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; ++i) {
        wchar_t buf[MAX_PATH];
        if (DragQueryFileW(hdrop, i, buf, MAX_PATH)) out.emplace_back(buf);
    }
    ReleaseStgMedium(&medium);
    return out;
}

STDMETHODIMP DropTarget::DragEnter(IDataObject* pDataObj, DWORD, POINTL pt, DWORD* pdwEffect) {
    bool files = HasFiles(pDataObj);
    active_ = files;
    if (files) {
        sink_->OnDragEnterFiles(pt);
        *pdwEffect = DROPEFFECT_COPY;
    } else {
        *pdwEffect = DROPEFFECT_NONE;
    }
    return S_OK;
}
STDMETHODIMP DropTarget::DragOver(DWORD, POINTL pt, DWORD* pdwEffect) {
    if (active_) { sink_->OnDragOver(pt); *pdwEffect = DROPEFFECT_COPY; }
    else *pdwEffect = DROPEFFECT_NONE;
    return S_OK;
}
STDMETHODIMP DropTarget::DragLeave() {
    active_ = false;
    sink_->OnDragLeave();
    return S_OK;
}
STDMETHODIMP DropTarget::Drop(IDataObject* pDataObj, DWORD, POINTL pt, DWORD* pdwEffect) {
    active_ = false;
    auto paths = ExtractPaths(pDataObj);
    sink_->OnDropFiles(paths, pt);
    *pdwEffect = paths.empty() ? DROPEFFECT_NONE : DROPEFFECT_COPY;
    return S_OK;
}

DropTarget* RegisterTrayDropTarget(HWND hwnd, ITrayDropSink* sink) {
    auto* target = new DropTarget(sink);
    // Drag/drop message delivery hardening -- same reasoning as the Python
    // build's ChangeWindowMessageFilterEx calls: let WM_DROPFILES /
    // WM_COPYDATA / WM_COPYGLOBALDATA through even if this process ends up
    // running at a different UIPI integrity level than the drag source.
    ChangeWindowMessageFilterEx(hwnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd, 0x0049 /*WM_COPYGLOBALDATA*/, MSGFLT_ALLOW, nullptr);
    HRESULT hr = RegisterDragDrop(hwnd, target);
    if (FAILED(hr)) { target->Release(); return nullptr; }
    return target;
}

bool StartFileDrag(HWND hwnd, const std::vector<std::wstring>& paths, DWORD* outEffect) {
    if (outEffect) *outEffect = DROPEFFECT_NONE;
    if (paths.empty()) return false;

    // DoDragDrop needs OLE (not just COM) on this thread. OleInitialize is reference-counted, so this is harmless if
    // main() already did it; if the thread was set up as multithreaded COM it fails with RPC_E_CHANGED_MODE (logged below).
    struct OleGuard { HRESULT hr; ~OleGuard() { if (SUCCEEDED(hr)) OleUninitialize(); } } ole{ OleInitialize(nullptr) };

    auto fail = [](const wchar_t* what, HRESULT hr) {
        wchar_t buf[128];
        swprintf_s(buf, L"[tray] drag-out: %s failed, hr=0x%08X\n", what, (unsigned)hr);
        OutputDebugStringW(buf);
        return false;
    };

    std::vector<PIDLIST_ABSOLUTE> pidls;
    for (auto& p : paths) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) pidls.push_back(pidl);
    }
    if (pidls.empty()) return fail(L"SHParseDisplayName", E_FAIL);

    // Absolute PIDLs -> IShellItemArray -> the shell's own data object (CF_HDROP, shell ID list, drag image ...).
    IShellItemArray* arr = nullptr;
    HRESULT hr = SHCreateShellItemArrayFromIDLists((UINT)pidls.size(), (PCIDLIST_ABSOLUTE_ARRAY)pidls.data(), &arr);
    for (auto pidl : pidls) CoTaskMemFree(pidl);
    if (FAILED(hr) || !arr) return fail(L"SHCreateShellItemArrayFromIDLists", hr);

    IDataObject* dataObj = nullptr;
    hr = arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&dataObj));
    arr->Release();
    if (FAILED(hr) || !dataObj) return fail(L"BindToHandler(DataObject)", hr);

    auto* src = new DropSource();
    DWORD effect = DROPEFFECT_NONE;
    // SHDoDragDrop = DoDragDrop plus the shell's drag image (the dragged file icons follow the cursor).
    hr = SHDoDragDrop(hwnd, dataObj, src, DROPEFFECT_COPY | DROPEFFECT_MOVE, &effect);
    dataObj->Release();
    src->Release();
    if (FAILED(hr)) return fail(L"SHDoDragDrop", hr);
    if (outEffect) *outEffect = effect;
    return hr == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
}
