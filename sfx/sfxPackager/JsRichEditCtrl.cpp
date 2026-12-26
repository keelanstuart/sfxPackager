#include "stdafx.h"

#include "JsRichEditCtrl.h"
#include "PropertyGrid.h"
#include <functional>
#include <memory>
#include <sstream>
#include <iomanip>
#include <locale>
#include <cmath>
#include <Pool.h>
#include <afxdlgs.h>
#include <richedit.h>
#include <richole.h>
#include <tom.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <limits>

#pragma comment(lib, "ole32.lib")

#ifdef SubclassWindow
#undef SubclassWindow
#endif

namespace JsEditorDetail
{
    using Item = CJsRichEditCtrl::ColorItem;
    struct Span
    {
        long begin;
        long end;
        Item item;
    };


    bool Identifier(TCHAR ch)
    {
        // Matches TinyJS's alphabetic/underscore identifier convention.
        return ::_istalpha(ch) != 0 || ch == _T('_');
    }

    bool Keyword(tstring_view word)
    {
        static constexpr tstring_view words[] =
        {
            _T("if"), _T("else"), _T("do"), _T("while"), _T("for"), _T("break"), _T("continue"),
            _T("function"), _T("return"), _T("var"), _T("true"), _T("false"), _T("null"),
            _T("undefined"), _T("new")
        };

		for (auto candidate : words)
        {
            if (word == candidate)
                return true;
        }

		return false;
    }

    // Portable core: cancellation checked inside long tokens as well as between them.
    bool Lex(const tstring &text, const std::unordered_set<tstring> &intrinsics,
        std::vector<Span> &spans, const std::atomic<unsigned long long> &revision,
        unsigned long long expected)
    {
        spans.clear();
        const size_t size = text.size();
        size_t p = 0;

		auto alive = [&]()
        {
            return revision.load(std::memory_order_relaxed) == expected;
        };

		auto advance = [&]()
        {
            p++;
            return (p & 1023) != 0 || alive();
        };

		while (p < size)
        {
            if (!alive())
                return false;

			if (_istspace(text[p]))
            {
                p++;
                continue;
            }

			const size_t begin = p;
            Item item = Item::Operator;

			if (text[p] == _T('/') && p + 1 < size && text[p + 1] == _T('/'))
            {
                item = Item::Comment;
                while (p < size && text[p] != _T('\r') && text[p] != _T('\n'))
                {
                    if (!advance())
                        return false;
                }
            }
            else if (text[p] == _T('/') && p + 1 < size && text[p + 1] == _T('*'))
            {
                item = Item::Comment;
                p += 2;
                while (p < size)
                {
                    if (text[p] == _T('*') && p + 1 < size && text[p + 1] == _T('/'))
                    {
                        p += 2;
                        break;
                    }

					if (!advance())
                        return false;
                }
            }
            else if (text[p] == _T('\'') || text[p] == _T('\"'))
            {
                item = Item::String;
                TCHAR quote = text[p++];
                while (p < size)
                {
                    TCHAR ch = text[p];

					if (!advance())
                        return false;

					if (ch == quote)
                        break;

					if (ch == _T('\\') && p < size && !advance())
                        return false;
                }
            }
            else if (_istdigit(text[p]))
            {
                item = Item::Number;
                if (text[p] == _T('0') && p + 1 < size && text[p + 1] == _T('x'))
                {
                    p += 2;
                    while (p < size && _istxdigit(text[p]))
                    {
                        if (!advance())
                            return false;
                    }
                }
                else
                {
                    while (p < size && _istdigit(text[p]))
                    {
                        if (!advance())
                            return false;
                    }
                    if (p < size && text[p] == _T('.'))
                    {
                        p++;
                        while (p < size && _istdigit(text[p]))
                        {
                            if (!advance())
                                return false;
                        }
                    }
                    if (p < size && (text[p] == _T('e') || text[p] == _T('E')))
                    {
                        p++;
                        if (p < size && text[p] == _T('-'))
                            p++;

						while (p < size && _istdigit(text[p]))
                        {
                            if (!advance())
                                return false;
                        }
                    }
                }
            }
            else if (Identifier(text[p]))
            {
                item = Item::Text;
                while (p < size && (Identifier(text[p]) || _istdigit(text[p])))
                {
                    if (!advance())
                        return false;
                }

				if (Keyword(tstring_view(text.data() + begin, p - begin)))
                    item = Item::Keyword;
            }
			else
			{
				p++;
			}

			spans.push_back({ static_cast<long>(begin), static_cast<long>(p), item });
        }

        // Second pass ignores comments between a name and '('. This also avoids
        // treating member calls obj.Log() as the global intrinsic Log().
        tstring qualified;
        for (size_t i = 0; i < spans.size(); i++)
        {
            if (!alive())
                return false;

			Span &span = spans[i];
            if (span.item != Item::Text)
                continue;

			size_t next = i + 1;
            while (next < spans.size() && spans[next].item == Item::Comment)
                next++;

			if (next == spans.size() || text[spans[next].begin] != _T('('))
                continue;

			span.item = Item::Function;
            qualified.assign(text, span.begin, span.end - span.begin);
            size_t first = i;
            bool completeName = true;

			while (first > 0)
            {
                size_t dot = first;
                do
                {
                    dot--;
                }
				while (dot > 0 && spans[dot].item == Item::Comment);

				if (text[spans[dot].begin] != _T('.'))
                    break;

				if (dot == 0)
                {
                    completeName = false;
                    break;
                }

				size_t name = dot;
                do
                {
                    name--;
                }
				while (name > 0 && spans[name].item == Item::Comment);

				if (spans[name].item != Item::Text)
                {
                    completeName = false;
                    break;
                }

				qualified.insert(0, _T("."));
                qualified.insert(0, text, spans[name].begin, spans[name].end - spans[name].begin);
                first = name;
            }

			// Declarations look like functions but are not calls to a native function.
            size_t prev = i;
            while (prev > 0 && spans[prev - 1].item == Item::Comment)
                prev--;

			const bool declaration = prev > 0 &&
                tstring_view(text.data() + spans[prev - 1].begin,
                    spans[prev - 1].end - spans[prev - 1].begin) == _T("function");

			if (completeName && !declaration && intrinsics.find(qualified) != intrinsics.end())
                span.item = Item::Intrinsic;
        }

		return alive();
    }

    void BuildLines(const tstring &text, std::vector<long> &lines)
    {
        lines.clear();
        lines.push_back(0);

		for (size_t i = 0; i < text.size(); i++)
        {
            if (text[i] == _T('\r') || text[i] == _T('\n'))
            {
                if (text[i] == _T('\r') && i + 1 < text.size() && text[i + 1] == _T('\n'))
                    i++;

				lines.push_back((long)(i + 1));
            }
        }
    }

    int LineAt(const std::vector<long>& lines, long position)
    {
        return static_cast<int>(std::upper_bound(lines.begin(), lines.end(), position) - lines.begin());
    }

    struct EditRange
    {
        long begin;
        long oldEnd;
        long newEnd;
    };

    EditRange Difference(const tstring &oldText, const tstring &newText, long prefixLimit = (std::numeric_limits<long>::max)())
    {
        size_t begin = 0;
        const size_t limit = (std::min)(static_cast<size_t>((std::max)(0L, prefixLimit)),
            (std::min)(oldText.size(), newText.size()));

		while (begin < limit && oldText[begin] == newText[begin])
            begin++;

		size_t oldEnd = oldText.size();
        size_t newEnd = newText.size();

		while (oldEnd > begin && newEnd > begin && oldText[oldEnd - 1] == newText[newEnd - 1])
        {
            oldEnd--;
            newEnd--;
        }

		return { static_cast<long>(begin), static_cast<long>(oldEnd), static_cast<long>(newEnd) };
    }

    int MoveBreakpoint(int line, const std::vector<long> &oldLines,
        const std::vector<long> &newLines, long oldLength, const EditRange &edit)
    {
        const long start = oldLines[static_cast<size_t>(line - 1)];
        const bool last = static_cast<size_t>(line) == oldLines.size();
        const long end = last ? oldLength : oldLines[static_cast<size_t>(line)];

		// Whole terminated line removed, or final nonempty line removed in full.
        if (edit.oldEnd > edit.begin && edit.begin <= start && edit.oldEnd >= end &&
            (!last || end > start || edit.begin < start))
            return 0;

		long anchor = start;
        if (start >= edit.oldEnd)
            anchor += edit.newEnd - edit.oldEnd;
        else if (start > edit.begin)
            anchor = edit.newEnd;

		return LineAt(newLines, (std::max)(0L, anchor));
    }
}

using namespace JsEditorDetail;

namespace
{
    constexpr uint64_t EditId = 101;
    constexpr uint64_t StatusId = 102;
    constexpr uint64_t GutterId = 103;
    constexpr UINT_PTR PollTimer = 1;
    constexpr UINT CmdUndo = 1001;
    constexpr UINT CmdRedo = 1002;
    constexpr UINT CmdCut = 1003;
    constexpr UINT CmdCopy = 1004;
    constexpr UINT CmdPaste = 1005;
    constexpr UINT CmdDelete = 1006;
    constexpr UINT CmdSelectAll = 1007;
    constexpr UINT CmdBreakpoint = 1008;
    constexpr UINT CmdColors = 1009;
    constexpr UINT CmdFunctions = 1010;

    class FunctionWizard;

    const TCHAR* const ColorNames[] =
    {
        _T("Background"), _T("Plain text"), _T("Keywords"), _T("Numbers"),
        _T("Strings"), _T("Comments"), _T("Function names"), _T("Intrinsic functions"),
        _T("Operators / punctuation"), _T("Gutter background"), _T("Line numbers"),
        _T("Breakpoints")
    };

    HMODULE RichEditModule()
    {
        // Intentionally process-lifetime: another editor may still use this class.
        static HMODULE module = LoadLibrary(_T("Msftedit.dll"));
        return module;
    }
}

CJsRichEditCtrl::ColorConfig::ColorConfig()
{
    values[(size_t)ColorItem::Background]		= RGB(255, 255, 255);
    values[(size_t)ColorItem::Text]				= RGB(32, 32, 32);
    values[(size_t)ColorItem::Keyword]			= RGB(0, 0, 0);
    values[(size_t)ColorItem::Number]			= RGB(61, 166, 18);
    values[(size_t)ColorItem::String]			= RGB(128, 64, 0);
    values[(size_t)ColorItem::Comment]			= RGB(64, 128, 64);
    values[(size_t)ColorItem::Function]			= RGB(64, 64, 192);
    values[(size_t)ColorItem::Intrinsic]		= RGB(64, 128, 255);
    values[(size_t)ColorItem::Operator]			= RGB(64, 0, 0);
    values[(size_t)ColorItem::GutterBackground] = RGB(192, 192, 192);
    values[(size_t)ColorItem::LineNumber]		= RGB(64, 64, 64);
    values[(size_t)ColorItem::Breakpoint]		= RGB(240, 35, 35);
}

COLORREF &CJsRichEditCtrl::ColorConfig::operator[](ColorItem item)
{
    return values[static_cast<int>(item)];
}

COLORREF CJsRichEditCtrl::ColorConfig::operator[](ColorItem item) const
{
    return values[static_cast<int>(item)];
}

struct CJsRichEditCtrl::Impl
{
    struct Edit : CRichEditCtrl
    {
        Impl* host = nullptr;
        LRESULT WindowProc(UINT message, WPARAM wParam, LPARAM lParam) override;

		BOOL PreTranslateMessage(MSG* message) override
		{
			if (message->message == WM_KEYDOWN)
			{
				bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
				bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
				bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;

				if (control && !alt && message->wParam == 'Z')
				{
					SendMessage(shift ? EM_REDO : EM_UNDO);
					return TRUE;
				}

				if (control && !alt && message->wParam == 'Y')
				{
					SendMessage(EM_REDO);
					return TRUE;
				}

				if (!control && !shift && !alt && message->wParam == VK_TAB)
				{
					// MFC can consume Tab as focus navigation before Rich Edit sees it.
					// Route it through our character handler exactly once.
					SendMessage(WM_CHAR, _T('\t'), message->lParam);
					return TRUE;
				}

				if (!alt && message->wParam == VK_DELETE)
				{
					// deliver to our WindowProc and then the native Rich Edit before the host consumes the key
					SendMessage(message->message, message->wParam, message->lParam);
					return TRUE;
				}
			}

			return CRichEditCtrl::PreTranslateMessage(message);
		}
    };

    struct Gutter : CWnd
    {
        Impl* host = nullptr;
        LRESULT WindowProc(UINT message, WPARAM wParam, LPARAM lParam) override;
    };

    struct ColorPopup : CWnd
    {
        Impl* host = nullptr;

		struct List : CListBox
        {
            ColorPopup* popup = nullptr;
            LRESULT WindowProc(UINT message, WPARAM wParam, LPARAM lParam) override
            {
                const LRESULT result = CListBox::WindowProc(message, wParam, lParam);
                if (popup && message == WM_LBUTTONUP)
                {
                    const CPoint point(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));

					CRect rect;
                    GetClientRect(&rect);

					BOOL outside = FALSE;
                    const UINT item = ItemFromPoint(point, outside);

					if (!outside && item < static_cast<UINT>(GetCount()) && point.x >= rect.right - popup->host->Scale(56))
                        popup->SendMessage(WM_COMMAND, MAKEWPARAM(201, LBN_DBLCLK), reinterpret_cast<LPARAM>(GetSafeHwnd()));
                }
                return result;
            }
        };

		List list;
        CStatic help;
        CButton primary;
        CButton secondary;
        CButton defaults;
        CButton close;
        void Open();
        void Layout();
        void Populate();
        void UpdateHelp();
        BOOL PreTranslateMessage(MSG* message) override;
        LRESULT WindowProc(UINT message, WPARAM wParam, LPARAM lParam) override;
    };

    CJsRichEditCtrl &owner;
    Edit edit;
    Gutter gutter;
    CStatusBarCtrl status;
    ColorPopup colorPopup;
    FunctionWizard* functionWizard = nullptr; // Owned by this Impl; UI thread only.
    CFont editorFont;
    CFont uiFont;
    CFont glyphFont;
    CString fontFace = _T("Consolas");
    int pointSize = 11;
    unsigned minDigits = 4;
    int gutterWidth = 70;
    int layoutWidth = -1;
    int layoutHeight = -1;
    int layoutGutter = -1;
    int glyphWidth = 24;
    int lineHeight = 18;
    int dpi = 96;
    ColorConfig colors;
    CString context;
    CString lastError;
    std::vector<IntrinsicFunction> intrinsics;
    std::vector<int> breakpoints;
    std::vector<int> movedBreakpoints;
    std::vector<BreakpointChange> breakpointNotifications;
    BreakpointCallback callback = nullptr;
    void* callbackData = nullptr;
    tstring text;
    tstring readBuffer;
    std::vector<long> lines = { 0 };
    std::vector<long> nextLines;
    bool formatting = false;
    bool resetting = false;
    bool destroyed = false;
    bool wasVisible = false;
    bool dirty = true;

	struct TextEdit
    {
        EditRange range;
        tstring removed;
        tstring inserted;
        size_t beforeLength;
        size_t afterLength;
    };

	std::vector<TextEdit> editHistory;
    int historyDirection = 0; // -1 undo, +1 redo, 0 ordinary editing.
    long prefixLimit = (std::numeric_limits<long>::max)();
    UINT delay = 150;
    ULONGLONG changedAt = 0;
    pool::IThreadPool* pool = nullptr;
    ITextDocument* document = nullptr;
    std::atomic<unsigned long long> revision{ 1 };
    std::atomic<bool> busy{ false };
    std::mutex resultMutex;
    bool resultReady = false;
    bool resultFailed = false;
    unsigned long long resultRevision = 0;
    tstring jobText;
    std::unordered_set<tstring> jobIntrinsics;
    std::vector<Span> workerSpans;
    std::vector<Span> resultSpans;
    std::vector<Span> uiSpans;

    explicit Impl(CJsRichEditCtrl &control) : owner(control)
    {
        edit.host = this;
        gutter.host = this;
        colorPopup.host = this;
    }

    ~Impl()
    {
        Stop();
    }

    int Scale(int value) const
    {
        return MulDiv(value, dpi, 96);
    }

    void MarkDirty()
    {
        revision.fetch_add(1, std::memory_order_relaxed);
        dirty = true;
        changedAt = GetTickCount64();
    }

    void Notify(const BreakpointChange &change)
    {
        // Host callbacks may inspect the control, but must not destroy it or edit
        // its text/breakpoints reentrantly. Post such operations to the UI thread.
        if (callback)
            callback(owner, change, callbackData);
    }

    bool Initialize();
    void Stop();
    void MakeFonts();
    void Layout();
    void ReadText(tstring &target) const;
    void Changed();
    void UpdateStatus();
    long Caret() const;
    int SelectedLines() const;
    void Tick();
    void ApplyColors();
    void PaintGutter();
    int HitLine(CPoint point) const;
    void ContextMenu(CPoint screenPoint, CWnd* source);
    bool IsFunctionWizardVisible() const;
    void ToggleFunctionWizard();
    void DestroyFunctionWizard();
    void SyncFunctionWizard(bool editorVisible);
    void RefreshFunctionWizardRegistry();
};

bool CJsRichEditCtrl::Impl::Initialize()
{
    if (!RichEditModule())
    {
        lastError = _T("Unable to load Msftedit.dll.");
        return false;
    }

	INITCOMMONCONTROLSEX common = { sizeof(common), ICC_BAR_CLASSES };
    InitCommonControlsEx(&common);

	const CString windowClass = AfxRegisterWndClass(CS_DBLCLKS, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr);

	if (!gutter.CreateEx(0, windowClass, _T("Line numbers and breakpoints"),
        WS_CHILD | WS_VISIBLE, CRect(0, 0, 0, 0), &owner, GutterId))
        return false;

	HWND rich = CreateWindowEx(0, _T("RICHEDIT50W"), _T(""),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL |
        ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_NOHIDESEL | ES_WANTRETURN,
        0, 0, 0, 0, owner.GetSafeHwnd(), (HMENU)EditId,
        AfxGetInstanceHandle(), nullptr);

	if (!rich)
        return false;

	if (!edit.SubclassWindow(rich))
    {
        ::DestroyWindow(rich);
        return false;
    }

	if (!status.Create(WS_CHILD | WS_VISIBLE | CCS_NOPARENTALIGN | CCS_NORESIZE, CRect(0, 0, 0, 0), &owner, StatusId))
        return false;

	int part = -1;
    status.SetParts(1, &part);
    edit.SendMessage(EM_EXLIMITTEXT, 0, 0x7FFFFFFE);
    edit.SendMessage(EM_SETTARGETDEVICE, 0, 1); // Disable wrapping.
    edit.SendMessage(EM_AUTOURLDETECT, FALSE, 0);
    edit.SetEventMask(edit.GetEventMask() | ENM_CHANGE | ENM_SELCHANGE | ENM_SCROLL);
    IRichEditOle* richOle = nullptr;
    edit.SendMessage(EM_GETOLEINTERFACE, 0, reinterpret_cast<LPARAM>(&richOle));
    if (richOle)
    {
        richOle->QueryInterface(__uuidof(ITextDocument), reinterpret_cast<void**>(&document));
        richOle->Release();
    }
    if (!document)
    {
        lastError = _T("Rich Edit's Text Object Model is unavailable.");
        return false;
    }

	MakeFonts();
    edit.SetBackgroundColor(FALSE, colors[ColorItem::Background]);

	Layout();
    ReadText(text);
    BuildLines(text, lines);
    UpdateStatus();

	if (!owner.SetTimer(PollTimer, 40, nullptr))
    {
        lastError = _T("Unable to create the editor timer.");
        return false;
    }

	return true;
}

void CJsRichEditCtrl::Impl::Stop()
{
    if (destroyed)
        return;

	destroyed = true;
    revision.fetch_add(1, std::memory_order_relaxed);

	if (owner.GetSafeHwnd())
        owner.KillTimer(PollTimer);

	if (colorPopup.GetSafeHwnd())
        colorPopup.DestroyWindow();

    DestroyFunctionWizard();

	if (pool)
    {
        // Workers never SendMessage or wait for the UI. Release joins workers.
        // Do not rely on this pool revision's queue-only WaitForAllTasks check.
        pool->Release();
        pool = nullptr;
    }

	if (document)
    {
        document->Release();
        document = nullptr;
    }
}

void CJsRichEditCtrl::Impl::MakeFonts()
{
    const BOOL modified = edit.GetModify();
    const DWORD mask = edit.GetEventMask();
    POINT scroll = {};
    edit.SendMessage(EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));

	CHARRANGE selection;
    edit.GetSel(selection);
    long unused = 0;
    const bool suspended = document && SUCCEEDED(document->Undo(tomSuspend, &unused));
    formatting = true;
    edit.SetEventMask(0);
    CClientDC dc(&owner);
    dpi = dc.GetDeviceCaps(LOGPIXELSY);

	// GetDpiForWindow if available, without requiring a particular SDK target.
    using GetDpi = UINT (WINAPI*)(HWND);
    const auto getDpi = reinterpret_cast<GetDpi>(GetProcAddress(GetModuleHandle(_T("user32.dll")), "GetDpiForWindow"));
	if (getDpi)
        dpi = static_cast<int>(getDpi(owner.GetSafeHwnd()));

	LOGFONT font = {};
    font.lfHeight = -MulDiv(pointSize, dpi, 72);
    font.lfCharSet = DEFAULT_CHARSET;
    font.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    _tcsncpy_s(font.lfFaceName, fontFace, _TRUNCATE);

	// Detach the font from HWNDs before deleting/replacing it.
    edit.SendMessage(WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(SYSTEM_FONT)), FALSE);
    editorFont.DeleteObject();
    editorFont.CreateFontIndirect(&font);
    edit.SetFont(&editorFont, FALSE);
    CFont* old = dc.SelectObject(&editorFont);
    TEXTMETRIC metrics = {};
    dc.GetTextMetrics(&metrics);
    lineHeight = metrics.tmHeight;
    dc.SelectObject(old);

	// UI and symbol fonts also owned by the control for its complete lifetime.
    if (!uiFont.GetSafeHandle())
    {
        font.lfHeight = -MulDiv(9, dpi, 72);
        font.lfPitchAndFamily = DEFAULT_PITCH;
        _tcscpy_s(font.lfFaceName, _T("Segoe UI"));
        uiFont.CreateFontIndirect(&font);
    }

	status.SetFont(&uiFont, FALSE);
    glyphFont.DeleteObject();
    font.lfHeight = -MulDiv(pointSize + 2, dpi, 72);
    _tcscpy_s(font.lfFaceName, _T("Segoe UI Symbol"));
	glyphFont.CreateFontIndirect(&font);

	PARAFORMAT para = {};
    para.cbSize = sizeof(para);
    para.dwMask = PFM_TABSTOPS;
    para.cTabCount = 1;

	// A single tab stop sets the repeating interval, in twips.
    para.rgxTabs[0] = MulDiv(metrics.tmAveCharWidth * 4, 1440, dpi);
    edit.SetSel(0, -1);
    edit.SetParaFormat(para);
    edit.SetSel(selection);

	if (suspended)
        document->Undo(tomResume, &unused);

	edit.SetModify(modified);
    edit.SendMessage(EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    formatting = false;

	edit.SetEventMask(mask);
}

void CJsRichEditCtrl::Impl::Layout()
{
    if (!edit.GetSafeHwnd() || !status.GetSafeHwnd())
        return;

	unsigned digits = minDigits;
    size_t count = lines.size();
    unsigned needed = 1;

	while (count >= 10)
    {
        needed++;
        count /= 10;
    }

	digits = (std::max)(digits, needed);
    CClientDC dc(&owner);
    CFont* old = dc.SelectObject(&editorFont);
    const int digitWidth = dc.GetTextExtent(_T("0")).cx;
    dc.SelectObject(old);
    glyphWidth = (std::max)(Scale(24), lineHeight + Scale(4));
    gutterWidth = glyphWidth + digitWidth * static_cast<int>(digits) + Scale(12);
    CRect rect;
    owner.GetClientRect(&rect);
    const int statusHeight = (std::min)(rect.Height(), Scale(24));
    const int width = (std::min)(gutterWidth, rect.Width());
    const int height = (std::max)(0, rect.Height() - statusHeight);

	if (layoutWidth != rect.Width() || layoutHeight != rect.Height() || layoutGutter != width)
    {
        layoutWidth = rect.Width();
        layoutHeight = rect.Height();
        layoutGutter = width;
        gutter.MoveWindow(0, 0, width, height);
        edit.MoveWindow(width, 0, (std::max)(0, rect.Width() - width), height);
        status.MoveWindow(0, height, rect.Width(), statusHeight);
    }

	gutter.Invalidate(FALSE);
}

void CJsRichEditCtrl::Impl::ReadText(tstring &target) const
{
#ifdef _UNICODE
	GETTEXTLENGTHEX length = { GTL_NUMCHARS | GTL_PRECISE, 1200 };
#else
	GETTEXTLENGTHEX length = { GTL_NUMBYTES | GTL_PRECISE, CP_ACP };
#endif

	const LRESULT count = edit.SendMessage(EM_GETTEXTLENGTHEX,
        reinterpret_cast<WPARAM>(&length), 0);

	target.resize(static_cast<size_t>((std::max)(LRESULT(0), count)) + 1);

	GETTEXTEX request = {};
    request.cb = static_cast<DWORD>(target.size() * sizeof(TCHAR));
    request.flags = GT_DEFAULT; // CR, not expanded CRLF: preserves Rich Edit offsets.

#ifdef _UNICODE
	request.codepage = 1200;
#else
	request.codepage = CP_ACP;
#endif

	const LRESULT actual = edit.SendMessage(EM_GETTEXTEX,
        reinterpret_cast<WPARAM>(&request), reinterpret_cast<LPARAM>(target.data()));

	target.resize(static_cast<size_t>((std::max)(LRESULT(0), actual)));
}

void CJsRichEditCtrl::Impl::Changed()
{
    if (formatting || resetting || destroyed)
        return;

	ReadText(readBuffer);

	if (readBuffer == text)
        return;

	EditRange change = Difference(text, readBuffer, prefixLimit);

	if (historyDirection != 0)
    {
        // Most recent matching transition disambiguates identical adjacent lines.
        // Rich Edit may coalesce typing into a larger undo; fallback to the diff.
        for (auto it = editHistory.rbegin(); it != editHistory.rend(); it++)
        {
            const bool undo = historyDirection < 0;
            const auto &from = undo ? it->inserted : it->removed;
            const auto &to = undo ? it->removed : it->inserted;
            const size_t fromLength = undo ? it->afterLength : it->beforeLength;
            const size_t toLength = undo ? it->beforeLength : it->afterLength;
            const size_t begin = static_cast<size_t>(it->range.begin);
            if (text.size() != fromLength || readBuffer.size() != toLength ||
                begin + from.size() > text.size() || begin + to.size() > readBuffer.size())
                continue;

			if (text.compare(begin, from.size(), from) != 0 ||
                readBuffer.compare(begin, to.size(), to) != 0 ||
                text.compare(0, begin, readBuffer, 0, begin) != 0 ||
                text.compare(begin + from.size(), tstring::npos,
                    readBuffer, begin + to.size(), tstring::npos) != 0)
                continue;

			change = { static_cast<long>(begin), static_cast<long>(begin + from.size()),
                static_cast<long>(begin + to.size()) };

			break;
        }
    }
    else
    {
        // Bounded metadata cache, not a competing text undo implementation.
        if (editHistory.size() == 128)
            editHistory.erase(editHistory.begin());

		editHistory.push_back({ change,
            text.substr(change.begin, change.oldEnd - change.begin),
            readBuffer.substr(change.begin, change.newEnd - change.begin),
            text.size(), readBuffer.size() });
    }
    BuildLines(readBuffer, nextLines);
    auto &notifications = breakpointNotifications;
    auto &moved = movedBreakpoints;
    notifications.clear();
    moved.clear();
    moved.reserve(breakpoints.size());

	for (int oldLine : breakpoints)
    {
        const int newLine = MoveBreakpoint(oldLine, lines, nextLines,
            static_cast<long>(text.size()), change);

		if (newLine == 0 || std::find(moved.begin(), moved.end(), newLine) != moved.end())
		{
			notifications.push_back({BreakpointAction::Removed, oldLine, 0});
		}
        else
        {
            moved.push_back(newLine);
            if (newLine != oldLine)
                notifications.push_back({ BreakpointAction::Moved, oldLine, newLine });
        }
    }

	breakpoints.swap(moved);
    text.swap(readBuffer);
    lines.swap(nextLines);
    MarkDirty();
    Layout();
    UpdateStatus();

	for (const auto &notification : notifications)
        Notify(notification);

    owner.OnTextChanged();
}

long CJsRichEditCtrl::Impl::Caret() const
{
    CHARRANGE range;
    edit.GetSel(range);
    long flags = 0;
    ITextSelection* selection = nullptr;

	if (document && SUCCEEDED(document->GetSelection(&selection)) && selection)
    {
        selection->GetFlags(&flags);
        selection->Release();
    }

	return (flags & tomSelStartActive) ? range.cpMin : range.cpMax;
}

int CJsRichEditCtrl::Impl::SelectedLines() const
{
    CHARRANGE range;
    edit.GetSel(range);

	if (range.cpMin == range.cpMax)
        return 0;

	return LineAt(lines, range.cpMax - 1) - LineAt(lines, range.cpMin) + 1;
}

void CJsRichEditCtrl::Impl::UpdateStatus()
{
    if (!status.GetSafeHwnd())
        return;

	const long position = Caret();
    const int line = LineAt(lines, position);
    const long column = position - lines[static_cast<size_t>(line - 1)] + 1;
    CString value;
    value.Format(_T("  Line %d, Character %ld"), line, column);

	const int selected = SelectedLines();
	if (selected > 0)
    {
        CString suffix;
        suffix.Format(_T("   |   %d line%s selected"), selected, selected == 1 ? _T("") : _T("s"));
        value += suffix;
    }

	status.SetText(value, 0, 0);
    gutter.Invalidate(FALSE);
}

void CJsRichEditCtrl::Impl::Tick()
{
    if (destroyed)
        return;

	// IsWindowVisible includes the ancestor chain, which catches hidden tab panes.
    const bool visible = owner.IsWindowVisible() && edit.IsWindowVisible();
    if (visible != wasVisible)
    {
        wasVisible = visible;
        MarkDirty();

		if (!visible)
        {
            if (colorPopup.GetSafeHwnd())
                colorPopup.ShowWindow(SW_HIDE);

        }
    }

    SyncFunctionWizard(visible);

	if (!visible)
        return;

	if (busy.load(std::memory_order_acquire))
        return;

	{
        std::lock_guard<std::mutex> lock(resultMutex);
        if (resultReady)
        {
            resultReady = false;
            if (resultRevision == revision.load(std::memory_order_relaxed))
            {
                if (resultFailed)
                {
                    lastError = _T("Background colorization failed (allocation or lexer exception).");
                    dirty = false; // Retry on the next edit or explicit request.
                }
                else
                {
                    uiSpans.swap(resultSpans);
                    ApplyColors();
                    dirty = false;
                }
            }
        }
    }

	if (!dirty || GetTickCount64() - changedAt < delay)
        return;

	if (!pool)
    {
        try
        {
            pool = ::pool::IThreadPool::Create(size_t(1));
        }
        catch (...)
        {
            pool = nullptr;
        }
        if (!pool)
        {
            lastError = _T("Unable to create the colorization worker pool.");
            dirty = false;
            return;
        }
    }

	const auto expected = revision.load(std::memory_order_relaxed);
    // One outstanding job; these buffers are never mutated while busy is true.
    jobText.assign(text);

	jobIntrinsics.clear();
	for (const auto &intrinsic : intrinsics)
	{
		jobIntrinsics.insert((LPCTSTR)intrinsic.name);
	}

	busy.store(true, std::memory_order_release);
    const HWND window = owner.GetSafeHwnd();
    bool queued = false;

	try
    {
        queued = pool->RunTask([this, expected, window](size_t)
        {
            bool complete = false;
            bool failed = false;
            try
            {
                // Read-only Win32 visibility check; lifetime is protected by Release/join.
                if (::IsWindowVisible(window))
                    complete = Lex(jobText, jobIntrinsics, workerSpans, revision, expected);
            }
            catch (...)
            {
                failed = true;
            }
            if (complete || failed)
            {
                std::lock_guard<std::mutex> lock(resultMutex);
                resultSpans.swap(workerSpans);
                resultRevision = expected;
                resultReady = true;
                resultFailed = failed;
            }
            busy.store(false, std::memory_order_release);
            return ::pool::IThreadPool::OK;
        });
    }
    catch (...)
    {
        queued = false;
    }

	if (!queued)
    {
        busy.store(false, std::memory_order_release);
        dirty = false;
        lastError = _T("Unable to queue the colorization task.");
    }
}

void CJsRichEditCtrl::Impl::ApplyColors()
{
    long unused = 0;
    if (!document || FAILED(document->Undo(tomSuspend, &unused)))
    {
        lastError = _T("Unable to suspend undo recording for syntax formatting.");
        return;
    }

	const BOOL modified = edit.GetModify();
    const DWORD events = edit.GetEventMask();
    POINT scroll = {};
    edit.SendMessage(EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    formatting = true;
    edit.SetEventMask(0);
    const bool frozen = SUCCEEDED(document->Freeze(&unused));
    bool success = true;
    ITextRange* range = nullptr;
    HRESULT hr = document->Range(0, static_cast<long>(text.size()), &range);

	if (SUCCEEDED(hr) && range)
    {
        auto setColor = [&](long begin, long end, COLORREF color)
        {
            ITextFont* font = nullptr;
            if (FAILED(range->SetRange(begin, end)) || FAILED(range->GetFont(&font)) || !font)
            {
                success = false;
                return;
            }

			if (FAILED(font->SetForeColor(static_cast<long>(color))))
                success = false;
            font->Release();
        };

		setColor(0, static_cast<long>(text.size()), colors[ColorItem::Text]);
        for (const auto &span : uiSpans)
        {
            if (span.item != ColorItem::Text)
                setColor(span.begin, span.end, colors[span.item]);
        }

		range->Release();
    }
	else
	{
		success = false;
	}

	edit.SetBackgroundColor(FALSE, colors[ColorItem::Background]);

	if (frozen)
        document->Unfreeze(&unused);

	document->Undo(tomResume, &unused);
    edit.SetModify(modified);
    edit.SendMessage(EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    edit.SetEventMask(events);
    formatting = false;
    lastError = success ? _T("") : _T("Unable to apply one or more syntax colors.");
    gutter.Invalidate(FALSE);
}

void CJsRichEditCtrl::Impl::PaintGutter()
{
    CPaintDC dc(&gutter);
    CRect rect;
    gutter.GetClientRect(&rect);

	// Small double-buffered gutter; avoids flashing during scroll and selection.
    CDC memory;
    memory.CreateCompatibleDC(&dc);
    CBitmap bitmap;
    bitmap.CreateCompatibleBitmap(&dc, (std::max)(1, rect.Width()), (std::max)(1, rect.Height()));

	CBitmap* oldBitmap = memory.SelectObject(&bitmap);
    memory.FillSolidRect(rect, colors[ColorItem::GutterBackground]);
    memory.SetBkMode(TRANSPARENT);

	CFont* oldFont = memory.SelectObject(&editorFont);
    memory.SetTextColor(colors[ColorItem::LineNumber]);

	CRect format;
    edit.GetRect(format);

	long first = static_cast<long>(edit.GetFirstVisibleLine());
    first = (std::max)(0L, first);
    for (size_t index = static_cast<size_t>(first); index < lines.size(); index++)
    {
        POINTL position = {};
        edit.SendMessage(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&position), lines[index]);

		if (position.y >= rect.bottom)
            break;

		if (position.y + lineHeight <= format.top)
            continue;

		CString number;
        number.Format(_T("%d"), static_cast<int>(index + 1));
        CRect lineRect(glyphWidth, position.y, rect.right - Scale(6), position.y + lineHeight);
        memory.DrawText(number, lineRect, DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

		if (owner.HasBreakpoint(static_cast<int>(index + 1)))
        {
            memory.SelectObject(&glyphFont);
            memory.SetTextColor(colors[ColorItem::Breakpoint]);
            RECT marker = { 0, position.y, glyphWidth, position.y + lineHeight };
            // U+2BC3 BLACK OCTAGON: monochrome stop-sign glyph, no bitmap/emoji.
            ::DrawTextW(memory.GetSafeHdc(), L"\x2BC3", 1, &marker,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            memory.SelectObject(&editorFont);
            memory.SetTextColor(colors[ColorItem::LineNumber]);
        }
    }

	memory.SelectObject(oldFont);
    dc.BitBlt(0, 0, rect.Width(), rect.Height(), &memory, 0, 0, SRCCOPY);
    memory.SelectObject(oldBitmap);
}

int CJsRichEditCtrl::Impl::HitLine(CPoint point) const
{
    CRect format;
    edit.GetRect(format);

	if (point.y < format.top)
        return 0;

	POINTL hit = { format.left, point.y };
    const long position = static_cast<long>(edit.SendMessage(EM_CHARFROMPOS, 0,
        reinterpret_cast<LPARAM>(&hit)));

	const int line = LineAt(lines, (std::max)(0L, position));
    POINTL top = {};
    edit.SendMessage(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&top), lines[line - 1]);

	return point.y >= top.y && point.y < top.y + lineHeight ? line : 0;
}

LRESULT CJsRichEditCtrl::Impl::Gutter::WindowProc(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_PAINT)
    {
        host->PaintGutter();
        return 0;
    }

	if (message == WM_ERASEBKGND)
        return 1;

	if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK)
    {
        const int line = host->HitLine(CPoint(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)));
        if (line > 0)
            host->owner.ToggleBreakpoint(line);

		host->edit.SetFocus();
        return 0;
    }

	if (message == WM_MOUSEWHEEL)
        return host->edit.SendMessage(message, wParam, lParam);

	if (message == WM_CONTEXTMENU)
    {
        host->ContextMenu(CPoint(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)), this);
        return 0;
    }

	return CWnd::WindowProc(message, wParam, lParam);
}

LRESULT CJsRichEditCtrl::Impl::Edit::WindowProc(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_CONTEXTMENU)
    {
        host->ContextMenu(CPoint(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)), this);
        return 0;
    }

	if (message == WM_GETDLGCODE)
        return CRichEditCtrl::WindowProc(message, wParam, lParam) | DLGC_WANTTAB | DLGC_WANTCHARS;

    if (message == WM_CHAR && wParam == _T('\t') &&
        !(GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000) &&
        !(GetKeyState(VK_SHIFT) & 0x8000))
    {
        // Insert an actual tab, rather than moving focus or depending on
        // the default Rich Edit dialog-key handling. EM_REPLACESEL passes
        // through this subclass and records the correct edit/breakpoint range.
        if (!(GetStyle() & ES_READONLY))
            ::SendMessageW(GetSafeHwnd(), EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"\t"));
        return 0;
    }

	if (message == WM_KEYDOWN && wParam == VK_F9)
    {
        host->owner.ToggleBreakpoint(LineAt(host->lines, host->Caret()));
        return 0;
    }

	if (message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000) && wParam == 'A')
    {
        SetSel(0, -1);
        return 0;
    }

	if (message == WM_PASTE)
    {
        // Re-enter this subclass so the replacement location is captured too.
        return SendMessage(EM_PASTESPECIAL, CF_UNICODETEXT, 0);
    }

	const int previousDirection = host->historyDirection;

	if (message == WM_UNDO || message == EM_UNDO)
        host->historyDirection = -1;
    else if (message == EM_REDO)
        host->historyDirection = 1;
    else if (message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000) && (wParam == 'Z' || wParam == 'Y'))
        host->historyDirection = (wParam == 'Y' || (GetKeyState(VK_SHIFT) & 0x8000)) ? 1 : -1;

	const long previousLimit = host->prefixLimit;
    if (message == WM_CHAR || message == WM_CUT || message == WM_CLEAR ||
        message == EM_REPLACESEL || message == EM_PASTESPECIAL ||
        (message == WM_KEYDOWN && wParam == VK_DELETE))
    {
        CHARRANGE range;
        GetSel(range);
        host->prefixLimit = range.cpMin;
        if (message == WM_CHAR && wParam == VK_BACK && range.cpMin == range.cpMax)
            host->prefixLimit = (std::max)(0L, range.cpMin - 1);
    }

	const LRESULT result = CRichEditCtrl::WindowProc(message, wParam, lParam);
    host->prefixLimit = previousLimit;
    host->historyDirection = previousDirection;

	if (message == WM_VSCROLL || message == WM_HSCROLL || message == WM_MOUSEWHEEL ||
        message == WM_KEYDOWN || message == WM_LBUTTONUP || message == EM_SCROLLCARET ||
        message == EM_SETSCROLLPOS || message == EM_LINESCROLL)
    {
        if (!host->formatting && !host->destroyed)
            host->UpdateStatus();
    }

	return result;
}

void CJsRichEditCtrl::Impl::ContextMenu(CPoint screenPoint, CWnd* source)
{
    int targetLine = LineAt(lines, Caret());

	if (screenPoint == CPoint(-1, -1))
    {
        POINTL position = {};
        edit.SendMessage(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&position), Caret());
        screenPoint = CPoint(position.x, position.y + lineHeight);
        edit.ClientToScreen(&screenPoint);
    }
    else
    {
        CPoint local = screenPoint;
        edit.ScreenToClient(&local);
        const int hit = HitLine(local);
        if (hit > 0)
            targetLine = hit;
    }

	UNREFERENCED_PARAMETER(source);
    CHARRANGE selection;
    edit.GetSel(selection);
    const bool selected = selection.cpMin != selection.cpMax;
    const bool writable = (edit.GetStyle() & ES_READONLY) == 0;
    CMenu menu;
    menu.CreatePopupMenu();

	auto add = [&](UINT id, LPCTSTR label, bool enabled)
    {
        menu.AppendMenu(MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), id, label);
    };

	add(CmdUndo, _T("&Undo\tCtrl+Z"), writable && edit.CanUndo());
    add(CmdRedo, _T("&Redo\tCtrl+Y"), writable && edit.SendMessage(EM_CANREDO));
    menu.AppendMenu(MF_SEPARATOR);
    add(CmdCut, _T("Cu&t\tCtrl+X"), writable && selected);
    add(CmdCopy, _T("&Copy\tCtrl+C"), selected);
    add(CmdPaste, _T("&Paste\tCtrl+V"), writable && IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(CmdDelete, _T("&Delete\tDel"), writable && selected);
    add(CmdSelectAll, _T("Select &all\tCtrl+A"), !text.empty());
    menu.AppendMenu(MF_SEPARATOR);
    menu.AppendMenu(MF_STRING | (owner.HasBreakpoint(targetLine) ? MF_CHECKED : 0),
        CmdBreakpoint, _T("Toggle &breakpoint\tF9"));
    menu.AppendMenu(MF_SEPARATOR);
    add(CmdColors, _T("&Colors..."), true);
	owner.BuildContextMenu(menu);
	menu.AppendMenu(MF_STRING | (IsFunctionWizardVisible() ? MF_CHECKED : MF_UNCHECKED),
					CmdFunctions, _T("Intrinsic &functions"));
	const UINT command = static_cast<UINT>(menu.TrackPopupMenu(
        TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPoint.x, screenPoint.y, &owner));

    if (command >= ContextMenuCommandFirst && command <= ContextMenuCommandLast &&
        owner.HandleContextMenuCommand(command))
        return;

	switch (command)
    {
		case CmdUndo:
			edit.Undo();
			break;

		case CmdRedo:
			edit.SendMessage(EM_REDO);
			break;

		case CmdCut:
			edit.Cut();
			break;

		case CmdCopy:
			edit.Copy();
			break;

		case CmdPaste:
			edit.SendMessage(WM_PASTE);
			break;

		case CmdDelete:
			edit.Clear();
			break;

		case CmdSelectAll:
			edit.SetSel(0, -1);
			break;

		case CmdBreakpoint:
			owner.ToggleBreakpoint(targetLine);
			break;

		case CmdColors:
			owner.ShowColorConfiguration();
			break;

		case CmdFunctions:
			owner.ShowIntrinsicFunctions();
			break;
    }
}

void CJsRichEditCtrl::Impl::ColorPopup::Open()
{
    if (!GetSafeHwnd())
    {
        const CString cls = AfxRegisterWndClass(CS_DBLCLKS, LoadCursor(nullptr, IDC_ARROW),
            reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1), nullptr);

		CRect bounds;
        host->owner.GetWindowRect(&bounds);
        bounds.left += host->Scale(30);
        bounds.top += host->Scale(30);
        bounds.right = bounds.left + host->Scale(420);
        bounds.bottom = bounds.top + host->Scale(400);
        MONITORINFO monitor = { sizeof(monitor) };

		if (GetMonitorInfo(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &monitor))
        {
            if (bounds.right > monitor.rcWork.right)
                bounds.OffsetRect(monitor.rcWork.right - bounds.right, 0);

			if (bounds.bottom > monitor.rcWork.bottom)
                bounds.OffsetRect(0, monitor.rcWork.bottom - bounds.bottom);

			if (bounds.left < monitor.rcWork.left)
                bounds.OffsetRect(monitor.rcWork.left - bounds.left, 0);

			if (bounds.top < monitor.rcWork.top)
                bounds.OffsetRect(0, monitor.rcWork.top - bounds.top);
        }

		if (!CreateEx(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, cls,
					  _T("Script colors"),
					  WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
					  bounds, &host->owner, 0))
		{
			return;
		}
    }

	Populate();
    Layout();
    ShowWindow(SW_SHOWNORMAL);
    SetForegroundWindow();

	list.SetFocus();
}

void CJsRichEditCtrl::Impl::ColorPopup::Layout()
{
    if (!list.GetSafeHwnd())
        return;

    CRect rect;
    GetClientRect(&rect);
    const int gap = host->Scale(10);
    const int buttonHeight = host->Scale(28);
    const int width = (std::max)(0, rect.Width() - 2 * gap);
    const int helpHeight = host->Scale(48);
    const int helpTop = (std::max)(gap, rect.Height() - gap * 3 - buttonHeight - helpHeight);
    list.MoveWindow(gap, gap, width, (std::max)(0, helpTop - 2 * gap));
    help.MoveWindow(gap, helpTop, width, helpHeight);
    const int y = rect.Height() - gap - buttonHeight;
    const int buttonWidth = (std::max)(0, (width - gap * 3) / 4);
    primary.MoveWindow(gap, y, buttonWidth, buttonHeight);
    secondary.MoveWindow(gap * 2 + buttonWidth, y, buttonWidth, buttonHeight);
    defaults.MoveWindow(gap * 3 + buttonWidth * 2, y, buttonWidth, buttonHeight);
    close.MoveWindow(gap * 4 + buttonWidth * 3, y, buttonWidth, buttonHeight);
}

void CJsRichEditCtrl::Impl::ColorPopup::Populate()
{
    const int previous = list.GetCurSel();
    list.ResetContent();
    for (const auto* name : ColorNames)
        list.AddString(name);
    if (list.GetCount() > 0)
        list.SetCurSel(std::max<int>(0, (std::min)(previous, list.GetCount() - 1)));
    UpdateHelp();
    list.Invalidate(FALSE);
}

void CJsRichEditCtrl::Impl::ColorPopup::UpdateHelp()
{
    CString message = _T("Click a color swatch (or double-click a row) to choose its color. ")
        _T("Changes preview immediately. Save uses the configuration hook.\r\nContext: ");
    message += host->context;
    help.SetWindowText(message);
}

// A resource-free function browser and parameter editor. All drafts use
// dialog-owned PowerProps; the installer document is never touched.
namespace
{
    enum class ArgumentType { Expression, String, Integer, Float, Boolean, File, Directory, RGB };
    struct WizardChoice
    {
        CString label, script; // Display label and formatted JavaScript literal.
    };

    struct WizardArgument : props::IProperty::IEnumProvider
    {
        CString name, description, filter;
        ArgumentType type = ArgumentType::Expression;
        bool expression = true;
        CString savedString;
        int64_t savedInt = 0;
        float savedFloat = 0;
        bool savedBool = false;
        bool hasMin = false, hasMax = false;
        double minimum = 0, maximum = 0;
        CString rangeText;
        std::vector<WizardChoice> choices;
        size_t savedChoice = 0;

        size_t GetNumValues(const props::IProperty*) const override { return choices.size(); }
        const TCHAR* GetValue(const props::IProperty*, size_t i, TCHAR* buf = nullptr,
                              size_t size = 0) const override
        {
            if (i >= choices.size())
                return _T("");
            if (buf && size)
            {
                _tcsncpy_s(buf, size, choices[i].label, _TRUNCATE);
                return buf;
            }
            return choices[i].label;
        }

        bool InRange(double value) const
        {
            return (!hasMin || value >= minimum) && (!hasMax || value <= maximum);
        }
    };

    ArgumentType ParseArgumentType(CString type)
    {
        type.Trim();
        type.MakeLower();
        if (type == _T("string")) return ArgumentType::String;
        if (type == _T("int")) return ArgumentType::Integer;
        if (type == _T("float") || type == _T("double")) return ArgumentType::Float;
        if (type == _T("bool")) return ArgumentType::Boolean;
        if (type == _T("filename")) return ArgumentType::File;
        if (type == _T("directory")) return ArgumentType::Directory;
        if (type == _T("rgb")) return ArgumentType::RGB;
        return ArgumentType::Expression; // Legacy names and unknown types remain verbatim expressions.
    }

    CString QuoteScriptString(LPCTSTR value)
    {
        // TinyJS recognizes only \\, \\" and \\n in double-quoted strings.
        // Its single-quoted form also recognizes \\r, \\t and \\a.
        CString result(_T("'"));
        for (const TCHAR* ch = value; ch && *ch; ++ch)
        {
            switch (*ch)
            {
            case _T('\\'): result += _T("\\\\"); break;
            case _T('\''): result += _T("\\'"); break;
            case _T('\n'): result += _T("\\n"); break;
            case _T('\r'): result += _T("\\r"); break;
            case _T('\t'): result += _T("\\t"); break;
            case _T('\a'): result += _T("\\a"); break;
            default: result += *ch; break;
            }
        }
        result += _T("'");
        return result;
    }

    CString FormatNumber(float number)
    {
        std::basic_ostringstream<TCHAR> out;
        out.imbue(std::locale::classic());
        out << std::setprecision(std::numeric_limits<float>::max_digits10) << number;
        CString value(out.str().c_str());
        value.Replace(_T("e+"), _T("e")); // TinyJS does not accept e+ notation.
        if (value.Find(_T('.')) < 0 && value.Find(_T('e')) < 0)
            value += _T(".0");
        return value;
    }

    template<class T>
    bool ReadNumber(const CString& text, T& value)
    {
        std::basic_istringstream<TCHAR> in(text.GetString());
        in.imbue(std::locale::classic());
        if (!(in >> value))
            return false;
        in >> std::ws;
        return in.eof() && std::isfinite(static_cast<double>(value));
    }

    // Quoted metadata strings use JS-style escapes. Bare strings are also
    // accepted for simple values, with backslashes left untouched.
    bool ReadString(CString text, CString& value)
    {
        text.Trim();
        value.Empty();
        if (text.IsEmpty())
            return true;
        const TCHAR q = text[0];
        if (q != _T('\'') && q != _T('"'))
        {
            value = text;
            return true;
        }
        for (int i = 1; i < text.GetLength(); ++i)
        {
            TCHAR ch = text[i];
            if (ch == q)
                return i == text.GetLength() - 1;
            if (ch == _T('\\'))
            {
                if (++i >= text.GetLength())
                    return false;
                ch = text[i];
                switch (ch)
                {
                case _T('n'): ch = _T('\n'); break;
                case _T('r'): ch = _T('\r'); break;
                case _T('t'): ch = _T('\t'); break;
                case _T('a'): ch = _T('\a'); break;
                case _T('\\'): case _T('\''): case _T('"'): break;
                default: return false;
                }
            }
            value += ch;
        }
        return false;
    }

    // Read a default into the normal literal storage, and return its
    // canonical script representation for comparing/mapping enum values.
    bool ReadDefault(WizardArgument& arg, CString text, CString& script)
    {
        text.Trim();
        switch (arg.type)
        {
        case ArgumentType::Expression:
            if (text.IsEmpty()) return false;
            script = arg.savedString = text;
            return true;
        case ArgumentType::Integer:
        case ArgumentType::RGB:
        {
            long long value = 0;
            if (!ReadNumber(text, value) || value < (std::numeric_limits<int>::min)() ||
                value > (std::numeric_limits<int>::max)() || !arg.InRange(static_cast<double>(value)))
                return false;
            if (arg.type == ArgumentType::RGB && (value < 0 || value > 0xffffff))
                return false;
            arg.savedInt = value;
            script.Format(_T("%lld"), value);
            return true;
        }
        case ArgumentType::Float:
            if (!ReadNumber(text, arg.savedFloat) || !arg.InRange(arg.savedFloat))
                return false;
            script = FormatNumber(arg.savedFloat);
            return true;
        case ArgumentType::Boolean:
            if (text == _T("true") || text == _T("1")) arg.savedBool = true;
            else if (text == _T("false") || text == _T("0")) arg.savedBool = false;
            else return false;
            script = arg.savedBool ? _T("true") : _T("false");
            return true;
        default:
            if (text.IsEmpty() || !ReadString(text, arg.savedString)) return false;
            script = QuoteScriptString(arg.savedString);
            return true;
        }
    }

    // Find the next delimiter outside quotes and balanced expression
    // brackets. Used for defaults (which can themselves be JS calls,
    // arrays or objects) and enum value lists.
    bool ScanValue(const CString& text, int& pos, TCHAR delimiter)
    {
        TCHAR quote = 0;
        std::vector<TCHAR> closing;
        for (; pos < text.GetLength(); ++pos)
        {
            const TCHAR ch = text[pos];
            if (quote)
            {
                if (ch == _T('\\')) { if (++pos >= text.GetLength()) return false; }
                else if (ch == quote) quote = 0;
                continue;
            }
            if (ch == delimiter && closing.empty())
                return true;
            if (ch == _T('\'') || ch == _T('"')) quote = ch;
            else if (ch == _T('(')) closing.push_back(_T(')'));
            else if (ch == _T('[')) closing.push_back(_T(']'));
            else if (ch == _T('{')) closing.push_back(_T('}'));
            else if (ch == _T(')') || ch == _T(']') || ch == _T('}'))
            {
                if (closing.empty() || closing.back() != ch) return false;
                closing.pop_back();
            }
        }
        return !quote && closing.empty();
    }

    bool ReadModifier(WizardArgument& arg, CString modifier)
    {
        modifier.Trim();
        if (modifier.IsEmpty()) return false;
        if (arg.type == ArgumentType::File)
        {
            // Standard MFC description|pattern|...|| filter.
            if (modifier.Right(2) != _T("||")) return false;
            int fields = 0, start = 0;
            for (int i = 0; i < modifier.GetLength() - 1; ++i)
                if (modifier[i] == _T('|'))
                {
                    if (i == start) return false;
                    ++fields;
                    start = i + 1;
                }
            if (!fields || fields % 2 || start != modifier.GetLength() - 1) return false;
            arg.filter = modifier;
            return true;
        }
        const int dots = modifier.Find(_T(".."));
        if ((arg.type == ArgumentType::Integer || arg.type == ArgumentType::Float) &&
            dots >= 0 && modifier.Find(_T('=')) < 0 && modifier.Find(_T('|')) < 0)
        {
            CString lo = modifier.Left(dots), hi = modifier.Mid(dots + 2);
            lo.Trim(); hi.Trim();
            arg.hasMin = !lo.IsEmpty(); arg.hasMax = !hi.IsEmpty();
            auto bound = [&](const CString& str, double& number)
            {
                if (arg.type == ArgumentType::Integer)
                {
                    int n = 0;
                    if (!ReadNumber(str, n)) return false;
                    number = n;
                }
                else
                {
                    float n = 0;
                    if (!ReadNumber(str, n)) return false;
                    number = n; // Compare with the precision of the float editor.
                }
                return true;
            };
            if ((!arg.hasMin && !arg.hasMax) ||
                (arg.hasMin && !bound(lo, arg.minimum)) ||
                (arg.hasMax && !bound(hi, arg.maximum)) ||
                (arg.hasMin && arg.hasMax && arg.minimum > arg.maximum))
                return false;
            arg.rangeText = modifier;
            return true;
        }
        if (arg.type != ArgumentType::String && arg.type != ArgumentType::Integer &&
            arg.type != ArgumentType::Float && arg.type != ArgumentType::Boolean)
            return false;
        // Label=value | Label=value. Labels are independent of script values.
        for (int pos = 0; pos < modifier.GetLength(); )
        {
            const int start = pos;
            if (!ScanValue(modifier, pos, _T('|'))) return false;
            CString part = modifier.Mid(start, pos - start);
            const int eq = part.Find(_T('='));
            if (eq < 0) return false;
            WizardChoice choice;
            choice.label = part.Left(eq);
            choice.label.Trim();
            if (choice.label.IsEmpty()) return false;
            for (const auto& existing : arg.choices)
                if (existing.label.CompareNoCase(choice.label) == 0) return false;
            WizardArgument temp;
            temp.type = arg.type;
            if (!ReadDefault(temp, part.Mid(eq + 1), choice.script)) return false;
            arg.choices.push_back(choice);
            if (pos == modifier.GetLength()) break;
            if (++pos == modifier.GetLength()) return false;
        }
        return !arg.choices.empty();
    }

    // name[:type[modifier]][(description)][=default], ...
    // Modifiers: enum label=value|..., numeric min..max (either end
    // may be empty), or an MFC filename filter. Description text has
    // balanced parentheses; quotes/apostrophes in it are ordinary text.
    bool ParseArguments(const CString& signature, std::vector<WizardArgument>& result)
    {
        std::vector<WizardArgument> args;
        const int length = signature.GetLength();
        int pos = 0;
        auto whitespace = [&]()
        {
            while (pos < length && _istspace(signature[pos])) ++pos;
        };
        auto until = [&](LPCTSTR delimiters)
        {
            const int start = pos;
            while (pos < length && !_tcschr(delimiters, signature[pos])) ++pos;
            CString value = signature.Mid(start, pos - start);
            value.Trim();
            return value;
        };
        while (pos < length)
        {
            whitespace();
            if (pos == length) break;
            if (signature[pos] == _T(',')) { ++pos; continue; } // Legacy empty entry.
            WizardArgument arg;
            arg.name = until(_T(":([=,)]"));
            if (arg.name.IsEmpty()) return false;
            if (pos < length && signature[pos] == _T(':'))
            {
                ++pos;
                arg.type = ParseArgumentType(until(_T("([=,)]")));
            }
            arg.expression = arg.type == ArgumentType::Expression;
            if (pos < length && signature[pos] == _T('['))
            {
                int start = ++pos;
                if (!ScanValue(signature, pos, _T(']')) || pos == length ||
                    !ReadModifier(arg, signature.Mid(start, pos - start))) return false;
                ++pos;
                whitespace();
            }
            if (pos < length && signature[pos] == _T('('))
            {
                const int start = ++pos;
                int depth = 1;
                for (; pos < length && depth; ++pos)
                {
                    if (signature[pos] == _T('(')) ++depth;
                    else if (signature[pos] == _T(')')) --depth;
                }
                if (depth) return false;
                arg.description = signature.Mid(start, pos - start - 1);
                arg.description.Trim();
                whitespace();
            }
            if (pos < length && signature[pos] == _T('='))
            {
                int start = ++pos;
                if (!ScanValue(signature, pos, _T(','))) return false;
                CString script;
                if (!ReadDefault(arg, signature.Mid(start, pos - start), script)) return false;
                if (!arg.choices.empty())
                {
                    size_t i = 0;
                    for (; i < arg.choices.size(); ++i)
                        if (arg.choices[i].script == script) break;
                    if (i == arg.choices.size()) return false;
                    arg.savedChoice = i;
                }
            }
            else if (!arg.InRange(0))
            {
                const double initial = arg.hasMin && arg.minimum > 0 ? arg.minimum : arg.maximum;
                if (arg.type == ArgumentType::Integer) arg.savedInt = static_cast<int64_t>(initial);
                else if (arg.type == ArgumentType::Float) arg.savedFloat = static_cast<float>(initial);
            }
            if (pos < length && signature[pos++] != _T(',')) return false;
            args.push_back(std::move(arg));
        }
        result.swap(args);
        return true;
    }

    class WizardPropertyGrid : public CPropertyGrid
    {
    public:
        std::function<void()> changed;
        std::function<void()> selectionChanged;

        void DetachForDestroy()
        {
            // WM_DESTROY is not a safe time to rebuild rows or reposition
            // their tooltip windows. The grid owns and destroys the rows.
            changed = nullptr;
            selectionChanged = nullptr;
            m_Props = nullptr;
        }

        void EnableParameterDescriptions()
        {
            const int rows = 5; // One heading plus several wrapped lines of help.
            const int height = GetRowHeight();
            m_nDescrHeight = height > 0 ? rows * height + height / 2 : -1;
            SetDescriptionRows(rows);
            EnableDescriptionArea(TRUE);
        }


        void OnChangeSelection(CWTFPropertyGridProperty*, CWTFPropertyGridProperty*) override
        {
            if (selectionChanged) selectionChanged();
        }

        void OnClickButton(CPoint point) override
        {
            CPropertyGrid::OnClickButton(point);
            // The file/folder browser replaces the variant without notifying
            // the grid, so explicitly synchronize the selected row.
            if (auto* item = GetCurSel())
            {
                auto* p = m_Props ? m_Props->GetPropertyById(
                    static_cast<props::FOURCHARCODE>(item->GetData())) : nullptr;
                if (p && (p->GetAspect() == props::IProperty::PA_FILENAME ||
                          p->GetAspect() == props::IProperty::PA_DIRECTORY))
                    OnPropertyChanged(item);
            }
        }

        void OnPropertyChanged(CWTFPropertyGridProperty* item) override
        {
            // CPropertyGrid::OnPropertyChanged assumes the active installer document
            // and view exist. Update the dialog-owned PowerProps instead.
            if (!m_Props || !item)
                return;
            auto* p = m_Props->GetPropertyById(static_cast<props::FOURCHARCODE>(item->GetData()));
            if (!p)
                return;
            const COleVariant value = item->GetValue();
            using P = props::IProperty;
            switch (p->GetType())
            {
            case P::PT_STRING:
                if (value.vt == VT_BSTR)
                {
                    const CString text(value.bstrVal);
                    // PowerProps' SetString short-circuits case-only changes.
                    if (text.Compare(p->AsString()) != 0 && text.CompareNoCase(p->AsString()) == 0)
                        p->SetInt(0); // Force a type change before restoring the exact spelling.
                    p->SetString(text);
                }
                break;
            case P::PT_INT:
                if (p->GetAspect() == P::PA_COLOR_RGB)
                    p->SetInt(static_cast<CWTFPropertyGridColorProperty*>(item)->GetColor());
                else if (value.vt == VT_I4)
                    p->SetInt(value.lVal);
                else if (value.vt == VT_I8)
                    p->SetInt(value.llVal);
                break;
            case P::PT_FLOAT:
                if (value.vt == VT_R4)
                    p->SetFloat(value.fltVal);
                else if (value.vt == VT_R8)
                    p->SetFloat(static_cast<float>(value.dblVal));
                break;
            case P::PT_ENUM:
                if (value.vt == VT_BSTR)
                    p->SetEnumValByString(value.bstrVal);
                break;
            case P::PT_BOOLEAN:
                if (value.vt == VT_BSTR)
                    p->SetBool(CString(value.bstrVal).CompareNoCase(_T("True")) == 0);
                break;
            default: break;
            }
            if (changed)
                changed();
        }
    };

    class FunctionWizard : public CDialog
    {
        using Intrinsic = CJsRichEditCtrl::IntrinsicFunction;
        enum : UINT { SearchID = 300, ListID, GridID, ExpressionID, PreviewID };
        static constexpr size_t NoFunction = static_cast<size_t>(-1);

        // Each function keeps its own temporary property set while this wizard
        // is open, so searching/switching never discards entered values.
        struct Draft
        {
            std::vector<WizardArgument> arguments;
            props::IPropertySet* properties = nullptr;

            ~Draft()
            {
                if (properties)
                    properties->Release();
            }
        };

        CJsRichEditCtrl& editor;
        std::vector<Intrinsic> functions; // Snapshot, refreshed when the registry changes.
        std::vector<std::unique_ptr<Draft>> drafts;
        Draft* active = nullptr;
        size_t activeIndex = NoFunction;
        CFont* font;
        CFont headingFont, previewFont;
        bool editable = false;
        WizardPropertyGrid grid;
        CEdit search, preview;
        CListBox list;
        CStatic signature, description, previewLabel, hint;
        CButton expressionButton, insert, cancel;
        CString call;
        bool valid = false;
        bool controlsReady = false;

        bool CanInsert() const
        {
            const auto& edit = editor.GetEdit();
            return editor.GetSafeHwnd() && edit.GetSafeHwnd() &&
                editor.IsWindowVisible() && edit.IsWindowVisible() &&
                editor.IsWindowEnabled() && edit.IsWindowEnabled() &&
                !(edit.GetStyle() & ES_READONLY);
        }

        void FocusEditor()
        {
            auto& edit = editor.GetEdit();
            if (editor.GetSafeHwnd() && edit.GetSafeHwnd() &&
                editor.IsWindowVisible() && edit.IsWindowVisible() &&
                editor.IsWindowEnabled() && edit.IsWindowEnabled())
            {
                // A floating owned tool window and the editor can be in
                // different top-level windows. Activate the editor's frame.
                if (HWND frame = ::GetAncestor(edit.GetSafeHwnd(), GA_ROOT))
                    ::SetActiveWindow(frame);
                edit.SetFocus();
            }
        }

        // Use dialog units for measurements, but lay out the controls from the
        // actual client rectangle so the wizard can be resized.
        CRect Bounds(int x, int y, int w, int h)
        {
            CRect r(x, y, x + w, y + h);
            MapDialogRect(&r);
            return r;
        }

        void Layout()
        {
            if (!controlsReady)
                return;
            CRect client;
            GetClientRect(&client);
            const int gx = Bounds(0, 0, 7, 0).Width();
            const int gy = Bounds(0, 0, 0, 7).Height();
            const int splitMin = Bounds(0, 0, 102, 0).Width();
            const int splitMax = Bounds(0, 0, 166, 0).Width();
            const int leftWidth = (std::max)(splitMin, (std::min)(splitMax, client.Width() / 3));
            const int right = gx * 2 + leftWidth;
            const int rightWidth = (std::max<int>)(0, client.right - right - gx);
            const int buttonWidth = Bounds(0, 0, 54, 0).Width();
            const int buttonHeight = Bounds(0, 0, 0, 16).Height();
            const int footerTop = client.bottom - gy - buttonHeight;
            const int headingHeight = Bounds(0, 0, 0, 16).Height();
            const int descriptionHeight = Bounds(0, 0, 0, 31).Height();
            const int previewHeight = Bounds(0, 0, 0, 40).Height();
            const int labelHeight = Bounds(0, 0, 0, 11).Height();
            const int previewTop = footerTop - gy - previewHeight;
            const int labelTop = previewTop - labelHeight - gy / 2;
            const int expressionTop = labelTop - buttonHeight - gy;
            const int descriptionTop = gy + headingHeight;
            const int gridTop = descriptionTop + descriptionHeight + gy / 2;
            const int modeWidth = Bounds(0, 0, 83, 0).Width();

            // Move the controls without painting each intermediate layout.
            // Windows otherwise copies pixels from their old positions during
            // live sizing, which can leave stale text or exposed control edges.
            struct Placement { CWnd* window; int x, y, width, height; };
            const Placement placements[] =
            {
                { &search, gx, gy, leftWidth, buttonHeight },
                { &list, gx, gy * 2 + buttonHeight, leftWidth,
                    (std::max)(0, footerTop - gy * 3 - buttonHeight) },
                { &signature, right, gy, rightWidth, headingHeight },
                { &description, right, descriptionTop, rightWidth, descriptionHeight },
                { &grid, right, gridTop, rightWidth, (std::max)(0, expressionTop - gy - gridTop) },
                { &expressionButton, right, expressionTop, modeWidth, buttonHeight },
                { &hint, right + modeWidth + gx, expressionTop,
                    (std::max)(0, rightWidth - modeWidth - gx), buttonHeight },
                { &previewLabel, right, labelTop, rightWidth, labelHeight },
                { &preview, right, previewTop, rightWidth, previewHeight },
                { &cancel, client.right - gx - buttonWidth, footerTop, buttonWidth, buttonHeight },
                { &insert, client.right - gx * 2 - buttonWidth * 2, footerTop, buttonWidth, buttonHeight }
            };

            const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS;
            HDWP batch = ::BeginDeferWindowPos(static_cast<int>(_countof(placements)));
            for (const auto& p : placements)
            {
                if (!batch) break;
                batch = ::DeferWindowPos(batch, p.window->GetSafeHwnd(), nullptr,
                    p.x, p.y, p.width, p.height, flags);
            }
            if (!batch || !::EndDeferWindowPos(batch))
                for (const auto& p : placements)
                    p.window->SetWindowPos(nullptr, p.x, p.y, p.width, p.height, flags);

            // The preview is a multiline standard EDIT. Its text formatting
            // rectangle must track the new client width to rewrap correctly.
            CRect textRect;
            preview.GetClientRect(&textRect);
            textRect.DeflateRect(Bounds(0, 0, 2, 1).Width(), Bounds(0, 0, 2, 1).Height());
            if (!textRect.IsRectEmpty())
                preview.SendMessage(EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&textRect));

            // Clear exposed regions and invalidate both the preview's text
            // and its border. Let the normal paint loop draw the final layout.
            RedrawWindow(nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
        }

        props::IProperty* Property(size_t index) const
        {
            return active->properties->GetPropertyById(static_cast<props::FOURCHARCODE>(index + 1));
        }

        static void SetLiteral(props::IProperty* p, const WizardArgument& arg)
        {
            using P = props::IProperty;
            p->SetAspect(P::PA_GENERIC);
            if (!arg.choices.empty())
            {
                p->SetEnumProvider(&arg);
                p->SetEnumVal(arg.savedChoice);
                return;
            }
            switch (arg.type)
            {
            case ArgumentType::String:
            case ArgumentType::File:
            case ArgumentType::Directory:
                p->SetString(arg.savedString);
                if (arg.type == ArgumentType::File) p->SetAspect(P::PA_FILENAME);
                if (arg.type == ArgumentType::Directory) p->SetAspect(P::PA_DIRECTORY);
                break;
            case ArgumentType::Integer: p->SetInt(arg.savedInt); break;
            case ArgumentType::Float: p->SetFloat(arg.savedFloat); break;
            case ArgumentType::Boolean:
                p->SetBool(arg.savedBool);
                p->SetAspect(P::PA_BOOL_TRUEFALSE);
                break;
            case ArgumentType::RGB:
                p->SetInt(arg.savedInt);
                p->SetAspect(P::PA_COLOR_RGB);
                break;
            default: p->SetString(arg.savedString); break;
            }
        }

        CString FormatArgument(size_t index, bool& ready) const
        {
            auto* p = Property(index);
            auto& arg = active->arguments[index];
            CString value;
            if (arg.expression)
            {
                value = p->AsString();
                value.Trim();
                if (value.IsEmpty())
                {
                    ready = false;
                    return _T("<") + arg.name + _T(">");
                }
                return value;
            }
            if (!arg.choices.empty())
            {
                const size_t i = static_cast<size_t>(p->AsInt());
                if (i < arg.choices.size())
                    return arg.choices[i].script;
                ready = false;
                return _T("<invalid choice>");
            }
            switch (arg.type)
            {
            case ArgumentType::Integer:
            case ArgumentType::RGB:
                if (!arg.InRange(static_cast<double>(p->AsInt())))
                {
                    ready = false;
                    return _T("<out of range>");
                }
                value.Format(_T("%lld"), static_cast<long long>(p->AsInt()));
                return value;
            case ArgumentType::Float:
            {
                const float number = p->AsFloat();
                if (!std::isfinite(number))
                {
                    ready = false;
                    return _T("<invalid number>");
                }
                if (!arg.InRange(number))
                {
                    ready = false;
                    return _T("<out of range>");
                }
                return FormatNumber(number);
            }
            case ArgumentType::Boolean: return p->AsBool() ? _T("true") : _T("false");
            default: return QuoteScriptString(p->AsString());
            }
        }

        void UpdateModeButton()
        {
            if (!controlsReady)
                return;
            const auto* row = grid.GetCurSel();
            const size_t id = row ? static_cast<size_t>(row->GetData()) : 0;
            const bool selectable = active && id && id <= active->arguments.size() &&
                active->arguments[id - 1].type != ArgumentType::Expression;
            expressionButton.EnableWindow(selectable);
            expressionButton.SetWindowText(selectable && active->arguments[id - 1].expression
                ? _T("Use literal") : _T("Use expression"));
        }

        void UpdatePreview()
        {
            if (!controlsReady)
                return;
            editable = CanInsert();
            valid = active != nullptr;
            call.Empty();
            if (active)
            {
                call = functions[activeIndex].name + _T("(");
                for (size_t i = 0; i < active->arguments.size(); ++i)
                {
                    if (i) call += _T(", ");
                    call += FormatArgument(i, valid);
                }
                call += _T(")"); // No semicolon: can be used in an expression.
            }
            preview.SetWindowText(call);
            insert.EnableWindow(editable && active != nullptr);
            UpdateModeButton();

            if (!active)
                hint.SetWindowText(_T(""));
            else if (!editable)
                hint.SetWindowText(_T("Script is read-only."));
            else if (active->arguments.empty())
                hint.SetWindowText(_T("No parameters."));
            else if (!valid)
                hint.SetWindowText(_T("Complete expressions and correct invalid values."));
            else
                hint.SetWindowText(_T("Use an expression for a variable or computed value."));
        }

        // CPropertyGrid uses a plain callback during SetActiveProperties;
        // it copies the returned filter into each file row synchronously.
        static const std::vector<WizardArgument>*& FilterArguments()
        {
            static thread_local const std::vector<WizardArgument>* args = nullptr;
            return args;
        }

        static LPCTSTR BrowseFilter(props::FOURCHARCODE id)
        {
            const auto* args = FilterArguments();
            if (args && id > 0 && static_cast<size_t>(id) <= args->size())
            {
                const auto& filter = (*args)[static_cast<size_t>(id) - 1].filter;
                if (!filter.IsEmpty()) return filter;
            }
            return _T("All files (*.*)|*.*||");
        }

        void BindGrid()
        {
            grid.SetActiveProperties(nullptr);
            if (!active)
                return;
            struct FilterScope
            {
                const std::vector<WizardArgument>*& slot;
                const std::vector<WizardArgument>* previous;
                FilterScope(const std::vector<WizardArgument>*& s, const std::vector<WizardArgument>* a)
                    : slot(s), previous(s) { slot = a; }
                ~FilterScope() { slot = previous; }
            } filters(FilterArguments(), &active->arguments);
            grid.SetActiveProperties(active->properties, nullptr, BrowseFilter);
            for (size_t i = 0; i < active->arguments.size(); ++i)
                if (auto* row = grid.FindItemByData(i + 1))
                {
                    const auto& arg = active->arguments[i];
                    // Keep the semantic description regardless of the input mode.
                    // The mode button already identifies whether a value is literal.
                    CString help = arg.description;
                    if (!arg.expression && !arg.rangeText.IsEmpty())
                    {
                        if (!help.IsEmpty()) help += _T("\r\n");
                        help += _T("Allowed range: ") + arg.rangeText + _T(" (inclusive).");
                    }
                    if (!help.IsEmpty())
                        row->SetDescription(help);
                    else if (arg.expression)
                        row->SetDescription(_T("JavaScript expression (inserted without quotes)."));
                }
        }

        size_t SelectedFunction() const
        {
            const int row = list.GetCurSel();
            if (row == LB_ERR)
                return NoFunction;
            const size_t index = static_cast<size_t>(list.GetItemData(row));
            return index < functions.size() ? index : NoFunction;
        }

        int RowForFunction(size_t index) const
        {
            for (int i = 0; i < list.GetCount(); ++i)
                if (static_cast<size_t>(list.GetItemData(i)) == index)
                    return i;
            return LB_ERR;
        }

        bool SelectFunction(size_t index)
        {
            if (index == activeIndex && active)
                return true;
            if (active && !grid.EndEditItem(TRUE))
                return false;

            if (index < functions.size() && !drafts[index])
            {
                auto draft = std::make_unique<Draft>();
                if (!ParseArguments(functions[index].parameters, draft->arguments))
                    return false;
                draft->properties = props::IPropertySet::CreatePropertySet();
                if (!draft->properties)
                    return false;
                for (size_t i = 0; i < draft->arguments.size(); ++i)
                {
                    auto* p = draft->properties->CreateProperty(
                        draft->arguments[i].name, static_cast<props::FOURCHARCODE>(i + 1));
                    if (!p)
                        return false;
                    SetLiteral(p, draft->arguments[i]);
                }
                drafts[index] = std::move(draft);
            }

            // Remove old grid items before repointing the current draft.
            grid.SetActiveProperties(nullptr);
            activeIndex = index < functions.size() ? index : NoFunction;
            active = activeIndex == NoFunction ? nullptr : drafts[activeIndex].get();
            if (active)
            {
                signature.SetWindowText(functions[activeIndex].name);
                description.SetWindowText(functions[activeIndex].description);
                BindGrid();
                if (grid.GetPropertyCount() > 0)
                    grid.SetCurSel(grid.GetProperty(0));
                grid.Invalidate(FALSE);
            }
            else
            {
                signature.SetWindowText(_T("No matching functions"));
                description.SetWindowText(_T(""));
            }
            UpdatePreview();
            return true;
        }

        void PopulateList()
        {
            if (!controlsReady)
                return;
            if (active && !grid.EndEditItem(TRUE))
                return;

            const size_t previous = activeIndex;
            CString filter;
            search.GetWindowText(filter);
            filter.Trim();
            filter.MakeLower();

            list.SetRedraw(FALSE);
            list.ResetContent();
            for (size_t i = 0; i < functions.size(); ++i)
            {
                const auto& entry = functions[i];
                CString searchable = entry.name + _T(" ") + entry.parameters + _T(" ") + entry.description;
                searchable.MakeLower();
                if (!filter.IsEmpty() && searchable.Find(filter) < 0)
                    continue;

                const int row = list.AddString(entry.name);
                if (row != LB_ERR && row != LB_ERRSPACE &&
                    list.SetItemData(row, static_cast<DWORD_PTR>(i)) == LB_ERR)
                    list.DeleteString(row);
            }
            // Horizontal scrolling remains available for qualified function names.
            CClientDC dc(&list);
            CFont* previousFont = dc.SelectObject(font);
            int extent = 0;
            for (int i = 0; i < list.GetCount(); ++i)
            {
                CString name;
                list.GetText(i, name);
                extent = (std::max<int>)(extent, dc.GetTextExtent(name).cx + Bounds(0, 0, 8, 0).Width());
            }
            if (previousFont)
                dc.SelectObject(previousFont);
            list.SetHorizontalExtent(extent);
            list.SetRedraw(TRUE);
            list.Invalidate(FALSE);

            int row = RowForFunction(previous);
            if (row == LB_ERR && list.GetCount() > 0)
                row = 0;
            list.SetCurSel(row);
            if (!SelectFunction(SelectedFunction()))
            {
                list.SetCurSel(RowForFunction(activeIndex));
                // If the previous draft is filtered out, leave nothing insertable.
                if (list.GetCurSel() == LB_ERR)
                    SelectFunction(NoFunction);
                AfxMessageBox(_T("Unable to prepare the selected function. Check its parameter metadata."), MB_ICONEXCLAMATION);
            }
        }

        void ToggleExpression()
        {
            if (!active || !grid.EndEditItem(TRUE))
                return;
            const auto* item = grid.GetCurSel();
            if (!item)
                return;
            const size_t id = static_cast<size_t>(item->GetData());
            if (!id || id > active->arguments.size())
                return;
            auto& arg = active->arguments[id - 1];
            if (arg.type == ArgumentType::Expression)
                return; // Untyped parameters are always expressions.
            auto* p = Property(id - 1);
            if (!arg.expression)
            {
                bool ready = true;
                const CString literal = FormatArgument(id - 1, ready);
                if (!arg.choices.empty())
                    arg.savedChoice = static_cast<size_t>(p->AsInt());
                else switch (arg.type)
                {
                case ArgumentType::Integer:
                case ArgumentType::RGB: arg.savedInt = p->AsInt(); break;
                case ArgumentType::Float: arg.savedFloat = p->AsFloat(); break;
                case ArgumentType::Boolean: arg.savedBool = p->AsBool(); break;
                default: arg.savedString = p->AsString(); break;
                }
                p->SetString(ready ? literal.GetString() : _T(""));
                p->SetAspect(props::IProperty::PA_GENERIC);
                arg.expression = true;
            }
            else
            {
                arg.expression = false;
                SetLiteral(p, arg); // Restore the most recent literal value.
            }

            BindGrid();
            if (auto* row = grid.FindItemByData(id))
            {
                grid.SetCurSel(row);
                grid.EnsureVisible(row);
            }
            grid.SetFocus();
            UpdatePreview();
        }

    public:
        FunctionWizard(CJsRichEditCtrl& target, const std::vector<Intrinsic>& entries, CFont* uiFont)
            : editor(target), functions(entries), drafts(entries.size()), font(uiFont)
        {
        }

        bool Open(CWnd* parent)
        {
            if (!GetSafeHwnd())
            {
                // Modeless template: no modal loop, no owner disabling.
                // All controls are created in OnInitDialog.
                struct alignas(DWORD) Template
                {
                    DLGTEMPLATE dialog;
                    WORD menu, windowClass, title;
                } resource = {};
                resource.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME |
                    WS_CLIPCHILDREN | DS_CENTER;
                resource.dialog.dwExtendedStyle = WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT;
                resource.dialog.cx = 505;
                resource.dialog.cy = 320;
                if (!CreateIndirect(&resource.dialog, parent) || !controlsReady)
                    return false;
            }

            RefreshEditorState();
            ShowWindow(SW_SHOW);
            SetActiveWindow();
            search.SetFocus();
            return true;
        }

        void Hide(bool returnFocus)
        {
            if (!GetSafeHwnd())
                return;
            if (controlsReady)
                grid.EndEditItem(TRUE); // Preserve the most recent grid edits/drafts.
            ShowWindow(SW_HIDE);
            if (returnFocus)
                FocusEditor();
        }

        void RefreshEditorState()
        {
            if (controlsReady && editable != CanInsert())
                UpdatePreview();
        }

        void RefreshRegistry(const std::vector<Intrinsic>& entries)
        {
            // Registry changes are uncommon (normally registered at startup).
            // Retain the selected function and drafts with unchanged metadata.
            CString selected;
            if (activeIndex < functions.size())
                selected = functions[activeIndex].name;
            if (controlsReady)
            {
                if (!grid.EndEditItem(TRUE))
                    grid.EndEditItem(FALSE);
                grid.SetActiveProperties(nullptr);
            }
            active = nullptr;
            activeIndex = NoFunction;
            std::vector<std::unique_ptr<Draft>> updated(entries.size());
            for (size_t i = 0; i < entries.size(); ++i)
            {
                if (entries[i].name == selected)
                    activeIndex = i;
                for (size_t j = 0; j < functions.size(); ++j)
                {
                    if (entries[i].name == functions[j].name &&
                        entries[i].parameters == functions[j].parameters)
                    {
                        updated[i] = std::move(drafts[j]);
                        break;
                    }
                }
            }
            functions = entries;
            drafts.swap(updated);
            if (controlsReady)
                PopulateList();
        }

    protected:
        BOOL OnInitDialog() override
        {
            CDialog::OnInitDialog();
            SetWindowText(_T("Insert Script Function"));
            const DWORD child = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS;
            const DWORD tab = child | WS_TABSTOP;
            const CRect initial(0, 0, 1, 1);
            // CPropertyGrid creates its own child scrollbar; do not add
            // WS_VSCROLL, which reserves an unpainted non-client strip.
            if (!search.Create(tab | WS_BORDER | ES_AUTOHSCROLL, initial, this, SearchID) ||
                !list.Create(tab | WS_BORDER | WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY |
                    LBS_NOINTEGRALHEIGHT | LBS_SORT, initial, this, ListID) ||
                !signature.Create(_T(""), child | SS_LEFT | SS_NOPREFIX, initial, this) ||
                !description.Create(_T(""), child | SS_LEFT | SS_NOPREFIX, initial, this) ||
                !grid.Create(tab | WS_BORDER, Bounds(170, 55, 325, 160), this, GridID) ||
                !expressionButton.Create(_T("Use expression"), tab | BS_PUSHBUTTON, initial, this, ExpressionID) ||
                !hint.Create(_T(""), child | SS_LEFT | SS_NOPREFIX, initial, this) ||
                !previewLabel.Create(_T("Preview"), child, initial, this) ||
                !preview.Create(tab | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL |
                    WS_VSCROLL | ES_READONLY, initial, this, PreviewID) ||
                !insert.Create(_T("Insert"), tab | BS_DEFPUSHBUTTON, initial, this, IDOK) ||
                !cancel.Create(_T("Close"), tab | BS_PUSHBUTTON, initial, this, IDCANCEL))
            {
                // Open() checks controlsReady and destroys a partial modeless window.
                return FALSE;
            }

            for (CWnd* control : { static_cast<CWnd*>(&search), static_cast<CWnd*>(&list),
                static_cast<CWnd*>(&signature), static_cast<CWnd*>(&description),
                static_cast<CWnd*>(&grid), static_cast<CWnd*>(&expressionButton), static_cast<CWnd*>(&hint),
                static_cast<CWnd*>(&previewLabel), static_cast<CWnd*>(&preview),
                static_cast<CWnd*>(&insert), static_cast<CWnd*>(&cancel) })
                control->SetFont(font);

            LOGFONT lf = {};
            if (font && font->GetLogFont(&lf))
            {
                LOGFONT code = lf;
                _tcscpy_s(code.lfFaceName, _countof(code.lfFaceName), _T("Consolas"));
                code.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
                if (previewFont.CreateFontIndirect(&code))
                    preview.SetFont(&previewFont);
                lf.lfWeight = FW_BOLD;
                lf.lfHeight = MulDiv(lf.lfHeight, 5, 4);
                if (headingFont.CreateFontIndirect(&lf))
                    signature.SetFont(&headingFont);
            }
            ::SendMessageW(search.GetSafeHwnd(), EM_SETCUEBANNER, TRUE,
                reinterpret_cast<LPARAM>(L"Find function..."));

            grid.EnableHeaderCtrl(TRUE, _T("Parameter"), _T("Value"));
            grid.SetVSDotNetLook();
            grid.EnableParameterDescriptions();
            grid.changed = [this]() { UpdatePreview(); };
            grid.selectionChanged = [this]() { UpdateModeButton(); };

            controlsReady = true;
            Layout();
            PopulateList();
            SetDefID(IDOK);
            search.SetFocus();
            return FALSE;
        }

        void OnOK() override
        {
            if (!CanInsert() || !active || !grid.EndEditItem(TRUE))
            {
                RefreshEditorState();
                return;
            }
            UpdatePreview();
            if (!valid)
            {
                AfxMessageBox(_T("Enter a value for each expression and correct any invalid or out-of-range values."), MB_ICONEXCLAMATION);
                return;
            }

            // Never cache the selection: the editor can be edited, or its
            // active script can change, while this window remains open.
            if (!CanInsert())
                return;
            auto& edit = editor.GetEdit();
            const CStringW insertion(call);
            edit.SendMessage(EM_STOPGROUPTYPING);
            ::SendMessageW(edit.GetSafeHwnd(), EM_REPLACESEL, TRUE,
                reinterpret_cast<LPARAM>(insertion.GetString()));
            edit.SendMessage(EM_STOPGROUPTYPING);
            FocusEditor(); // Keep this wizard open for the next insertion.
        }

        void OnCancel() override
        {
            Hide(true);
        }

        void FocusArguments()
        {
            if (!active)
                return;
            if (grid.GetPropertyCount() > 0)
                grid.SetFocus();
            else if (editable)
                insert.SetFocus();
        }

        BOOL PreTranslateMessage(MSG* message) override
        {
            // Enter while filtering/navigating chooses the function, not Insert.
            if (message->message == WM_KEYDOWN && message->wParam == VK_RETURN &&
                (message->hwnd == search.GetSafeHwnd() || message->hwnd == list.GetSafeHwnd()))
            {
                FocusArguments();
                return TRUE;
            }
            return CDialog::PreTranslateMessage(message);
        }

        LRESULT WindowProc(UINT message, WPARAM wParam, LPARAM lParam) override
        {
            if (message == WM_CLOSE)
            {
                OnCancel();
                return 0;
            }
            if (message == WM_DESTROY)
            {
                controlsReady = false;
                grid.DetachForDestroy();
                active = nullptr; // Rebind the saved draft if the HWND is recreated.
            }
            if (message == WM_SIZE && controlsReady && wParam != SIZE_MINIMIZED)
                Layout();
            if (message == WM_GETMINMAXINFO && controlsReady)
            {
                const LRESULT result = CDialog::WindowProc(message, wParam, lParam);
                auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
                CRect minimum = Bounds(0, 0, 410, 285);
                ::AdjustWindowRectEx(&minimum, GetStyle(), FALSE, GetExStyle());
                info->ptMinTrackSize.x = minimum.Width();
                info->ptMinTrackSize.y = minimum.Height();
                return result;
            }

            if (message == WM_COMMAND && controlsReady)
            {
                const UINT id = LOWORD(wParam);
                const UINT code = HIWORD(wParam);
                if (id == SearchID && code == EN_CHANGE)
                {
                    PopulateList();
                    return 0;
                }
                if (id == ListID && code == LBN_SELCHANGE)
                {
                    if (!SelectFunction(SelectedFunction()))
                    {
                        list.SetCurSel(RowForFunction(activeIndex));
                        AfxMessageBox(_T("Unable to prepare the selected function. Check its parameter metadata."), MB_ICONEXCLAMATION);
                    }
                    return 0;
                }
                if (id == ListID && code == LBN_DBLCLK)
                {
                    FocusArguments();
                    return 0;
                }
                if (id == ExpressionID && code == BN_CLICKED)
                {
                    ToggleExpression();
                    return 0;
                }
            }
            return CDialog::WindowProc(message, wParam, lParam);
        }
    };
}

bool CJsRichEditCtrl::Impl::IsFunctionWizardVisible() const
{
    return functionWizard && functionWizard->GetSafeHwnd() && functionWizard->IsWindowVisible();
}

void CJsRichEditCtrl::Impl::ToggleFunctionWizard()
{
    if (destroyed || !edit.GetSafeHwnd())
        return;

    if (IsFunctionWizardVisible())
    {
        functionWizard->Hide(true);
        return;
    }

    if (!functionWizard)
        functionWizard = new FunctionWizard(owner, intrinsics, &uiFont);

    CWnd* parent = owner.GetTopLevelParent();
    if (!functionWizard->Open(parent ? parent : &owner))
    {
        DestroyFunctionWizard();
        lastError = _T("Unable to create the function wizard.");
    }
}

void CJsRichEditCtrl::Impl::DestroyFunctionWizard()
{
    if (!functionWizard)
        return;
    FunctionWizard* wizard = functionWizard;
    functionWizard = nullptr;
    if (wizard->GetSafeHwnd())
        wizard->DestroyWindow();
    delete wizard;
}

void CJsRichEditCtrl::Impl::SyncFunctionWizard(bool editorVisible)
{
    if (!IsFunctionWizardVisible())
        return;
    if (!editorVisible)
        functionWizard->Hide(false);
    else
        functionWizard->RefreshEditorState();
}

void CJsRichEditCtrl::Impl::RefreshFunctionWizardRegistry()
{
    if (functionWizard)
        functionWizard->RefreshRegistry(intrinsics);
}

BOOL CJsRichEditCtrl::Impl::ColorPopup::PreTranslateMessage(MSG* message)
{
    if (message->message == WM_KEYDOWN && message->wParam == VK_ESCAPE)
    {
        SendMessage(WM_CLOSE);
        return TRUE;
    }

	if (message->message == WM_KEYDOWN &&
        (message->wParam == VK_RETURN || message->wParam == VK_SPACE) &&
        message->hwnd == list.GetSafeHwnd())
    {
        SendMessage(WM_COMMAND, MAKEWPARAM(201, LBN_DBLCLK), reinterpret_cast<LPARAM>(list.GetSafeHwnd()));
        return TRUE;
    }

	if (IsDialogMessage(message))
        return TRUE;

	return CWnd::PreTranslateMessage(message);
}

LRESULT CJsRichEditCtrl::Impl::ColorPopup::WindowProc(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_CREATE)
    {
        list.popup = this;
        const DWORD child = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
        const DWORD listStyle = child | WS_VSCROLL | WS_BORDER | LBS_NOTIFY |
            LBS_NOINTEGRALHEIGHT | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS;

        if (!list.Create(listStyle, CRect(0, 0, 0, 0), this, 201))
            return -1;
        list.SetFont(&host->uiFont);
        list.SetItemHeight(0, host->Scale(28));

        if (!help.Create(_T(""), WS_CHILD | WS_VISIBLE | SS_LEFT, CRect(0, 0, 0, 0), this, 202) ||
            !primary.Create(_T("Save"), child | BS_PUSHBUTTON, CRect(0, 0, 0, 0), this, 203) ||
            !secondary.Create(_T("Reload"), child | BS_PUSHBUTTON, CRect(0, 0, 0, 0), this, 204) ||
            !defaults.Create(_T("Defaults"), child | BS_PUSHBUTTON, CRect(0, 0, 0, 0), this, 205) ||
            !close.Create(_T("Close"), child | BS_PUSHBUTTON, CRect(0, 0, 0, 0), this, 206))
            return -1;
        help.SetFont(&host->uiFont);
        primary.SetFont(&host->uiFont);
        secondary.SetFont(&host->uiFont);
        defaults.SetFont(&host->uiFont);
        close.SetFont(&host->uiFont);

		return 0;
    }

	if (message == WM_SIZE)
    {
        Layout();
        return 0;
    }

	if (message == WM_GETMINMAXINFO)
    {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize = { host->Scale(360), host->Scale(280) };
        return 0;
    }

	if (message == WM_CLOSE)
    {
        ShowWindow(SW_HIDE); // Keep controls alive; no self-deleting CWnd ownership.
        host->edit.SetFocus();
        return 0;
    }

	if (message == WM_MEASUREITEM)
    {
        auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        measure->itemHeight = host->Scale(28);
        return TRUE;
    }

	if (message == WM_DRAWITEM)
    {
        const auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (draw->itemID >= static_cast<UINT>(ColorItem::Count))
            return TRUE;

		CDC dc;
        dc.Attach(draw->hDC);
        CRect rect(draw->rcItem);
        const bool selected = (draw->itemState & ODS_SELECTED) != 0;

		dc.FillSolidRect(rect, GetSysColor(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
        dc.SetTextColor(GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
        dc.SetBkMode(TRANSPARENT);

		CRect label = rect;
        label.left += host->Scale(8);
        label.right -= host->Scale(64);
        dc.DrawText(ColorNames[draw->itemID], label, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

		CRect swatch = rect;
        swatch.left = swatch.right - host->Scale(56);
        swatch.DeflateRect(host->Scale(5), host->Scale(5));
        dc.FillSolidRect(swatch, host->colors[static_cast<ColorItem>(draw->itemID)]);
        dc.Draw3dRect(swatch, GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT));

		if (draw->itemState & ODS_FOCUS)
            dc.DrawFocusRect(rect);

		dc.Detach();

		return TRUE;
    }

	if (message == WM_COMMAND)
    {
        const UINT id = LOWORD(wParam);
        const UINT notification = HIWORD(wParam);

		if (id == 206)
        {
            SendMessage(WM_CLOSE);
            return 0;
        }

		if (id == 201 && notification == LBN_SELCHANGE)
        {
            UpdateHelp();
            return 0;
        }

		const bool choose = id == 201 && notification == LBN_DBLCLK;
        if (choose)
        {
            const int selected = list.GetCurSel();
            if (selected >= 0)
            {
                const auto item = static_cast<ColorItem>(selected);
                CColorDialog picker(host->colors[item], CC_FULLOPEN, this);
                if (picker.DoModal() == IDOK)
                {
                    ColorConfig value = host->colors;
                    value[item] = picker.GetColor();
                    host->owner.SetColors(value);
                }
            }

			return 0;
        }

		if (id == 203)
        {
            if (!host->owner.SaveColors())
                help.SetWindowText(_T("Save hook returned false; implement SaveColorConfiguration()."));
            else
                help.SetWindowText(_T("Colors saved for this context."));

			return 0;
        }

		if (id == 204)
        {
            if (!host->owner.LoadColors())
                help.SetWindowText(_T("Load hook returned false; current colors were retained."));

			return 0;
        }

		if (id == 205)
        {
            host->owner.SetColors(ColorConfig());
            return 0;
        }
    }

	return CWnd::WindowProc(message, wParam, lParam);
}

CJsRichEditCtrl::CJsRichEditCtrl() : m_impl(new Impl(*this))
{
}

CJsRichEditCtrl::~CJsRichEditCtrl()
{
    // Tear down HWNDs while derived state is still valid.
    if (GetSafeHwnd())
        DestroyWindow();

	delete m_impl;
}

BOOL CJsRichEditCtrl::Create(CWnd* parent, const RECT &rect, UINT id, DWORD style)
{
    if (!parent || GetSafeHwnd() || m_impl->destroyed)
        return FALSE;

	const CString cls = AfxRegisterWndClass(CS_DBLCLKS, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr);

	return CreateEx(WS_EX_CONTROLPARENT, cls, _T("Script editor"), style, rect, parent, id);
}

LRESULT CJsRichEditCtrl::WindowProc(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
		case WM_CREATE:
			return m_impl->Initialize() ? 0 : -1;

		case WM_SIZE:
			m_impl->Layout();
			return 0;

		case WM_SETFOCUS:
			if (m_impl->edit.GetSafeHwnd())
				m_impl->edit.SetFocus();
			return 0;

		case WM_ERASEBKGND:
			return 1;

		case WM_TIMER:
			if (wParam == PollTimer)
			{
				m_impl->Tick();
				return 0;
			}
			break;

		case WM_SHOWWINDOW:
			if (!wParam)
			{
				m_impl->MarkDirty();
				if (m_impl->colorPopup.GetSafeHwnd())
					m_impl->colorPopup.ShowWindow(SW_HIDE);
                m_impl->SyncFunctionWizard(false);
			}
			break;

		case 0x02E3: // WM_DPICHANGED_AFTERPARENT (also works with older SDK macros).
			m_impl->MakeFonts();
			m_impl->Layout();
			m_impl->MarkDirty();
			return 0;

		case WM_COMMAND:
			if (LOWORD(wParam) == EditId)
			{
				if (HIWORD(wParam) == EN_CHANGE)
					m_impl->Changed();
				else if (HIWORD(wParam) == EN_VSCROLL || HIWORD(wParam) == EN_HSCROLL)
					m_impl->gutter.Invalidate(FALSE);
			}
			break; // Preserve normal MFC notification routing.

		case WM_NOTIFY:
			if (reinterpret_cast<NMHDR*>(lParam)->idFrom == EditId &&
				reinterpret_cast<NMHDR*>(lParam)->code == EN_SELCHANGE && !m_impl->formatting)
				m_impl->UpdateStatus();
			break;

		case WM_CONTEXTMENU:
			m_impl->ContextMenu(CPoint(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)), this);
			return 0;

		case WM_DESTROY:
			m_impl->Stop();
			break;
    }

	return CWnd::WindowProc(message, wParam, lParam);
}

CRichEditCtrl &CJsRichEditCtrl::GetEdit()
{
    return m_impl->edit;
}

const CRichEditCtrl &CJsRichEditCtrl::GetEdit() const
{
    return m_impl->edit;
}

CStatusBarCtrl &CJsRichEditCtrl::GetStatusBar()
{
    return m_impl->status;
}

CString CJsRichEditCtrl::GetText() const
{
    // Export conventional Windows CRLF; internal Rich Edit offsets use one CR.
    tstring exported;
    exported.reserve(m_impl->text.size());

	for (TCHAR ch : m_impl->text)
    {
        exported.push_back(ch);

		if (ch == _T('\r'))
            exported.push_back(_T('\n'));
    }

	return CString(exported.c_str());
}

void CJsRichEditCtrl::SetText(LPCTSTR text)
{
    ASSERT(m_impl->edit.GetSafeHwnd());

	if (!m_impl->edit.GetSafeHwnd())
        return;

    m_impl->resetting = true;

#ifdef _UNICODE
	SETTEXTEX request = {ST_DEFAULT, 1200};
#else
	SETTEXTEX request = {ST_DEFAULT, CP_ACP};
#endif

	m_impl->edit.SendMessage(EM_SETTEXTEX, reinterpret_cast<WPARAM>(&request), reinterpret_cast<LPARAM>(text));
    m_impl->edit.EmptyUndoBuffer();

	m_impl->editHistory.clear();

	m_impl->edit.SetModify(FALSE);
    m_impl->ReadText(m_impl->text);

	BuildLines(m_impl->text, m_impl->lines);
    m_impl->resetting = false;

	ClearBreakpoints(true);
    m_impl->MarkDirty();
    m_impl->Layout();
    m_impl->UpdateStatus();
}

void CJsRichEditCtrl::SetReadOnly(bool readOnly)
{
    m_impl->edit.SetReadOnly(readOnly ? TRUE : FALSE);
    m_impl->SyncFunctionWizard(IsWindowVisible() && m_impl->edit.IsWindowVisible());
}

void CJsRichEditCtrl::GoTo(int line, int column)
{
    line = (std::max)(1, (std::min)(line, static_cast<int>(m_impl->lines.size())));

	const long start = m_impl->lines[line - 1];

	const long end = static_cast<size_t>(line) < m_impl->lines.size() ?
        m_impl->lines[line] - 1 : static_cast<long>(m_impl->text.size());

	const long offset = (std::min)(static_cast<long>((std::max)(1, column) - 1), end - start);

	m_impl->edit.SetSel(start + offset, start + offset);
    m_impl->edit.SendMessage(EM_SCROLLCARET);
    m_impl->UpdateStatus();
}

void CJsRichEditCtrl::GetCaretPosition(int &line, int &column) const
{
    const long position = m_impl->Caret();
    line = LineAt(m_impl->lines, position);

	column = static_cast<int>(position - m_impl->lines[line - 1] + 1);
}

int CJsRichEditCtrl::GetSelectedLineCount() const
{
    return m_impl->SelectedLines();
}

void CJsRichEditCtrl::SetBreakpointCallback(BreakpointCallback callback, void* userData)
{
    m_impl->callback = callback;
    m_impl->callbackData = userData;
}

bool CJsRichEditCtrl::SetBreakpoint(int line, bool enabled, bool notify)
{
    if (line < 1 || static_cast<size_t>(line) > m_impl->lines.size())
        return false;

	auto &points = m_impl->breakpoints;
    auto position = std::lower_bound(points.begin(), points.end(), line);

	const bool exists = position != points.end() && *position == line;
	if (exists == enabled)
        return false;

	if (enabled)
        points.insert(position, line);
    else
        points.erase(position);

	if (m_impl->gutter.GetSafeHwnd())
        m_impl->gutter.Invalidate(FALSE);

	if (notify)
        m_impl->Notify({ enabled ? BreakpointAction::Added : BreakpointAction::Removed, enabled ? 0 : line, enabled ? line : 0 });

	return true;
}

bool CJsRichEditCtrl::ToggleBreakpoint(int line)
{
    return SetBreakpoint(line, !HasBreakpoint(line));
}

bool CJsRichEditCtrl::HasBreakpoint(int line) const
{
    return std::binary_search(m_impl->breakpoints.begin(), m_impl->breakpoints.end(), line);
}

void CJsRichEditCtrl::ClearBreakpoints(bool notify)
{
    std::vector<int> removed;
    removed.swap(m_impl->breakpoints);

	if (m_impl->gutter.GetSafeHwnd())
        m_impl->gutter.Invalidate(FALSE);

	if (notify)
    {
        for (int line : removed)
            m_impl->Notify({ BreakpointAction::Removed, line, 0 });
    }
}

const std::vector<int> &CJsRichEditCtrl::GetBreakpoints() const
{
    return m_impl->breakpoints;
}

void CJsRichEditCtrl::RegisterIntrinsic(LPCTSTR name, LPCTSTR parameters, LPCTSTR description)
{
    if (!name || !*name)
        return;

	IntrinsicFunction* found = nullptr;

	for (auto &entry : m_impl->intrinsics)
    {
        if (entry.name == name)
        {
            found = &entry;
            break;
        }
    }

	if (!found)
    {
        m_impl->intrinsics.emplace_back();
        found = &m_impl->intrinsics.back();
    }

	found->name = name;
    found->parameters = parameters ? parameters : _T("");
    found->description = description ? description : _T("");

	m_impl->MarkDirty();
    m_impl->RefreshFunctionWizardRegistry();
}

void CJsRichEditCtrl::ClearIntrinsics()
{
    m_impl->intrinsics.clear();
    m_impl->MarkDirty();
    m_impl->RefreshFunctionWizardRegistry();
}

const std::vector<CJsRichEditCtrl::IntrinsicFunction> &CJsRichEditCtrl::GetIntrinsics() const
{
    return m_impl->intrinsics;
}

void CJsRichEditCtrl::ShowIntrinsicFunctions()
{
    m_impl->ToggleFunctionWizard();
}

void CJsRichEditCtrl::SetConfigurationContext(LPCTSTR context)
{
    m_impl->context = context ? context : _T("");

	if (m_impl->colorPopup.GetSafeHwnd())
        m_impl->colorPopup.UpdateHelp();
}

const CString &CJsRichEditCtrl::GetConfigurationContext() const
{
    return m_impl->context;
}

const CJsRichEditCtrl::ColorConfig &CJsRichEditCtrl::GetColors() const
{
    return m_impl->colors;
}

void CJsRichEditCtrl::SetColors(const ColorConfig &colors)
{
    m_impl->colors = colors;
    m_impl->MarkDirty();

	if (m_impl->edit.GetSafeHwnd())
    {
        m_impl->edit.SetBackgroundColor(FALSE, colors[ColorItem::Background]);
        m_impl->gutter.Invalidate(FALSE);
    }

	if (m_impl->colorPopup.GetSafeHwnd())
        m_impl->colorPopup.list.Invalidate(FALSE);
}

bool CJsRichEditCtrl::LoadColors()
{
    ColorConfig colors = m_impl->colors;
    if (!LoadColorConfiguration(m_impl->context, colors))
        return false;

	SetColors(colors);

	return true;
}

bool CJsRichEditCtrl::SaveColors()
{
    return SaveColorConfiguration(m_impl->context, m_impl->colors);
}

bool CJsRichEditCtrl::LoadColorConfiguration(LPCTSTR context, ColorConfig &colors)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(colors);

	return false;
}

bool CJsRichEditCtrl::SaveColorConfiguration(LPCTSTR context, const ColorConfig &colors)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(colors);

	return false;
}

void CJsRichEditCtrl::ShowColorConfiguration()
{
    m_impl->colorPopup.Open();
}

void CJsRichEditCtrl::SetEditorFont(LPCTSTR face, int pointSize)
{
    m_impl->fontFace = face && *face ? face : _T("Consolas");
    m_impl->pointSize = (std::max)(6, (std::min)(72, pointSize));

	if (m_impl->edit.GetSafeHwnd())
    {
        m_impl->MakeFonts();
        m_impl->Layout();
        m_impl->MarkDirty();
    }
}

void CJsRichEditCtrl::SetMinimumLineNumberDigits(unsigned digits)
{
    m_impl->minDigits = (std::max)(1U, (std::min)(10U, digits));

	if (GetSafeHwnd())
        m_impl->Layout();
}

void CJsRichEditCtrl::SetColorizeDelay(UINT milliseconds)
{
    m_impl->delay = milliseconds;
}

void CJsRichEditCtrl::RequestColorization()
{
    m_impl->MarkDirty();
}

const CString &CJsRichEditCtrl::GetLastError() const
{
    return m_impl->lastError;
}

void CJsRichEditCtrl::BuildContextMenu(CMenu& menu)
{
    UNREFERENCED_PARAMETER(menu);
}

bool CJsRichEditCtrl::HandleContextMenuCommand(UINT command)
{
    UNREFERENCED_PARAMETER(command);
    return false;
}

void CJsRichEditCtrl::OnTextChanged()
{
}
