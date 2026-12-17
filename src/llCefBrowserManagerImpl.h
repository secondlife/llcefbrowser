/**
 *
 * @file llCefBrowserManagerImpl.h
 * @brief Internal implementation class behind llCefBrowserManager's pimpl interface.
 *
 * $LicenseInfo:firstyear=2023&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2023, Linden Research, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#pragma once
#include "include/cef_request_context.h"
#include "llCefBrowser.h"
#include "llCefBrowserHandle.h"
#include <functional>
#include <string>
#include <vector>

// Internal implementation behind llCefBrowserManager's public pimpl
// interface. Never included by consuming applications - owns every
// offscreen browser created through it and TWO CefRequestContexts (each
// with its own on-disk cache / cookie jar): a "UI" one, for browsers backing
// 2D floater/UI media, and a "prim" one, for browsers backing in-world
// (MOAP/parcel/prim) media. Deliberately separate stores - see CreateBrowser
// and SetCookie's own comments - so a cookie (e.g. the Viewer's OpenID
// login cookie) set on the UI store is never visible to prim-hosted content,
// which may be controlled by an untrusted third party. Designed for rapid
// create/destroy churn: handles are (index, generation) pairs into a
// recycled slot vector.
class llCefBrowserManagerImpl {
    public:
        llCefBrowserManagerImpl(const std::string& uiCachePath, const std::string& primCachePath);
        ~llCefBrowserManagerImpl();

        // isUI selects which CefRequestContext (and therefore which cookie
        // store) the new browser uses - see the class comment above. Pass
        // true for 2D floater/UI media, false for in-world/prim media.
        llCefBrowserHandle CreateBrowser(const std::string& url, int width, int height, bool isUI);
        void DestroyBrowser(llCefBrowserHandle handle);
        bool DestroyLastBrowser();
        void DestroyAll();

        bool IsValid(llCefBrowserHandle handle) const;
        llCefBrowser* Get(llCefBrowserHandle handle);
        const llCefBrowser* Get(llCefBrowserHandle handle) const;

        void SetUserData(llCefBrowserHandle handle, void* userData);
        void* GetUserData(llCefBrowserHandle handle);

        // The UI-context cache directory this manager was constructed with,
        // exactly as passed to the constructor (empty for in-memory-only mode).
        const std::string& GetCachePath() const;

        int GetWidth(llCefBrowserHandle handle) const;
        int GetHeight(llCefBrowserHandle handle) const;

        void ResizeBrowser(llCefBrowserHandle handle, int width, int height, bool clearImmediately);

        void RequestRepaint(llCefBrowserHandle handle);
        void SetRepaintRate(llCefBrowserHandle handle, int fps);
        void SetHidden(llCefBrowserHandle handle, bool hidden);

        bool CopyLatestFrame(llCefBrowserHandle handle, std::vector<uint8_t>& dst, int& w, int& h, llCefRect* dirty);

        bool CanGoBack(llCefBrowserHandle handle) const;
        void GoBack(llCefBrowserHandle handle);
        bool CanGoForward(llCefBrowserHandle handle) const;
        void GoForward(llCefBrowserHandle handle);
        bool IsLoading(llCefBrowserHandle handle) const;
        void Reload(llCefBrowserHandle handle, bool ignoreCache);
        void StopLoad(llCefBrowserHandle handle);
        void Navigate(llCefBrowserHandle handle, const std::string& url);

        void Undo(llCefBrowserHandle handle);
        void Redo(llCefBrowserHandle handle);
        void Copy(llCefBrowserHandle handle);
        void Cut(llCefBrowserHandle handle);
        void Paste(llCefBrowserHandle handle);
        void Delete(llCefBrowserHandle handle);
        void SelectAll(llCefBrowserHandle handle);

        void SetPageZoom(llCefBrowserHandle handle, float zoomLevel);
        void SetRenderScale(llCefBrowserHandle handle, float scale);

        // Always targets the UI context. If alsoPrimContext is also true, the same
        // cookie is additionally (best-effort, no separate reporting) mirrored into
        // the prim context too - see the class comment above for why that's opt-in
        // per call rather than the default.
        void SetCookie(const std::string& url, const std::string& name, const std::string& value,
                       const std::string& domain, const std::string& path, bool httpOnly, bool secure,
                       std::function<void(bool)> callback, bool alsoPrimContext = false);
        void GetCookies(std::function<void(const std::vector<llCefCookie>&)> callback);
        void DeleteAllCookies(std::function<void(int)> callback);
        void DeleteCookiesForUrl(const std::string& url, bool alsoPrimContext, std::function<void(int)> callback);

        void SetOnPageChangedCallback(llCefBrowserHandle handle, std::function<void()> callback);
        void SetOnCursorChangedCallback(llCefBrowserHandle handle, std::function<void(llCefCursorType)> callback);
        void SetOnAddressChangeCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);
        void SetOnTitleChangeCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);
        void SetOnStatusMessageCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);
        void SetOnConsoleMessageCallback(llCefBrowserHandle handle, std::function<void(const std::string&, const std::string&, int)> callback);
        void SetOnTooltipCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);
        void SetOnLoadStartCallback(llCefBrowserHandle handle, std::function<void()> callback);
        void SetOnLoadEndCallback(llCefBrowserHandle handle, std::function<void(int)> callback);
        void SetOnLoadingStateChangeCallback(llCefBrowserHandle handle, std::function<void(bool, bool, bool)> callback);
        void SetOnLoadErrorCallback(llCefBrowserHandle handle, std::function<void(int, const std::string&, const std::string&)> callback);
        void SetOnQueryCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);
        void SetOnFileDialogCallback(llCefBrowserHandle handle, std::function<void(int64_t, llCefFileDialogMode, const std::string&, const std::string&, const std::vector<std::string>&)> callback);
        void RespondToFileDialog(llCefBrowserHandle handle, int64_t dialogId, const std::vector<std::string>& filePaths);
        void SetOnAuthRequestCallback(llCefBrowserHandle handle, std::function<void(int64_t, const std::string&, const std::string&, int, const std::string&, const std::string&, bool)> callback);
        void RespondToAuthRequest(llCefBrowserHandle handle, int64_t requestId, bool proceed,
                                   const std::string& username, const std::string& password);
        void SetOnCustomSchemeURLCallback(llCefBrowserHandle handle, std::function<void(const std::string&, bool, bool)> callback);
        void SetOnOpenPopupCallback(llCefBrowserHandle handle, std::function<void(const std::string&, const std::string&)> callback);
        void SetOnPageSourceRetrievedCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback, size_t maxBytes);
        void SetOnJSDialogCallback(llCefBrowserHandle handle, std::function<bool(const std::string&, llCefJSDialogType, const std::string&, const std::string&)> callback);
        void SetOnBeforeUnloadCallback(llCefBrowserHandle handle, std::function<bool(const std::string&, bool)> callback);
        void SetOnDownloadUpdatedCallback(llCefBrowserHandle handle, std::function<void(const std::string&, llCefDownloadState)> callback);
        void SetOnBeforeBrowseCallback(llCefBrowserHandle handle, std::function<void(const std::string&, bool, bool)> callback);
        void SetOnRenderProcessTerminatedCallback(llCefBrowserHandle handle, std::function<void(int, int)> callback);
        void SetOnAudioStreamStartedCallback(llCefBrowserHandle handle, std::function<void(int, int, int)> callback);
        void SetOnAudioStreamPacketCallback(llCefBrowserHandle handle, std::function<void(const float* const*, int, int64_t, int)> callback);
        void SetOnAudioStreamStoppedCallback(llCefBrowserHandle handle, std::function<void()> callback);
        void SetOnAudioStreamErrorCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);

        void SendMouseClickEvent(llCefBrowserHandle handle, int x, int y, llCefMouseButton button, bool mouseUp, int clickCount);
        void SendMouseMoveEvent(llCefBrowserHandle handle, int x, int y, bool mouseLeave);
        void SendMouseWheelEvent(llCefBrowserHandle handle, int x, int y, int deltaY);
        void SendKeyEvent(llCefBrowserHandle handle, llCefKeyEventType type, uint32_t modifiers,
                          int windows_key_code, int native_key_code, uint32_t character,
                          uint32_t unmodified_character, bool is_system_key);
        void SetFocus(llCefBrowserHandle handle, bool focus);
        void SetAudioMuted(llCefBrowserHandle handle, bool mute);
        void ShowDevTools(llCefBrowserHandle handle);
        void ExecuteJavaScript(llCefBrowserHandle handle, const std::string& code);

        size_t LiveBrowserCount() const;

        // Note the narrower callback vs. the internal llCefBrowser type: the
        // public llCefBrowserManager::ForEachBrowser only ever hands out a
        // llCefBrowserHandle, never a reference to this CEF-facing class.
        void ForEachBrowser(const std::function<void(llCefBrowserHandle)>& fn);

        void Tick();

        // Called by llCefBrowser::OnBeforeClose to complete phase 2 of
        // destruction.
        void NotifyBrowserClosed(llCefBrowserHandle handle);

    private:
        struct Slot
        {
            CefRefPtr<llCefBrowser> mBrowser;
            uint32_t mGeneration = 0;
            bool mClosing = false;
        };

        CefRefPtr<CefRequestContext> mUIContext;
        CefRefPtr<CefRequestContext> mPrimContext;
        std::vector<Slot> mSlots;
        std::vector<uint32_t> mFreeList;
        std::string mCachePath;
};
