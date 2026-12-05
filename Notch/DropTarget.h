#pragma once
// DropTarget.h -- real OLE drag-drop, replacing the Python _TrayDropSource /
// _TrayDropTarget pywin32 COM wrappers with plain C++ COM objects.
//
// ITrayDropSink is implemented by Tray/Overlay; DropTarget forwards the
// four IDropTarget calls to it. StartFileDrag() drives a drag-out using
// SHCreateDataObject() (so we don't have to hand-roll IDataObject/HGLOBAL
// marshalling for CF_HDROP) plus a minimal IDropSource.

#include <windows.h>
#include <oleidl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <atomic>
#include <string>
#include <vector>

struct ITrayDropSink {
    virtual void OnDragEnterFiles(POINTL pt) = 0;
    virtual void OnDragOver(POINTL pt) = 0;
    virtual void OnDragLeave() = 0;
    virtual void OnDropFiles(const std::vector<std::wstring>& paths, POINTL pt) = 0;
    virtual ~ITrayDropSink() = default;
};

class DropSource : public IDropSource {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) override;
    STDMETHODIMP GiveFeedback(DWORD dwEffect) override;
private:
    std::atomic<ULONG> ref_{1};
};

class DropTarget : public IDropTarget {
public:
    explicit DropTarget(ITrayDropSink* sink) : sink_(sink) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP DragEnter(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override;
    STDMETHODIMP DragOver(DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override;
    STDMETHODIMP DragLeave() override;
    STDMETHODIMP Drop(IDataObject* pDataObj, DWORD grfKeyState, POINTL pt, DWORD* pdwEffect) override;
private:
    static bool HasFiles(IDataObject* obj);
    static std::vector<std::wstring> ExtractPaths(IDataObject* obj);
    std::atomic<ULONG> ref_{1};
    ITrayDropSink* sink_;
    bool active_ = false;
};

// Registers hwnd as an OLE drop target backed by `sink`. Call
// RevokeDragDrop(hwnd) + release the returned target on teardown.
DropTarget* RegisterTrayDropTarget(HWND hwnd, ITrayDropSink* sink);

// Kicks off a real OS drag-out of the given files (e.g. a held tray chip
// past the movement threshold). Blocking call -- run it once
// DRAG_START_THRESHOLD is exceeded on a WM_MOUSEMOVE with the button down.
// Returns true if the drop landed somewhere (so the caller should remove
// the chip from the tray).
bool StartFileDrag(HWND hwnd, const std::vector<std::wstring>& paths, DWORD* outEffect = nullptr);
