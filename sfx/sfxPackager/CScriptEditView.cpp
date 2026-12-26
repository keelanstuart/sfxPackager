#include "stdafx.h"
#include "sfxPackager.h"
#include "CScriptEditView.h"
#include "sfxPackagerDoc.h"

namespace
{
	enum
	{
		CID_STAGE = 1,
		CID_SELECTOR,
		CID_EDITOR
	};

	struct ScriptVariable
	{
		LPCTSTR name;
		LPCTSTR description;
		unsigned stages;
	};

	constexpr unsigned FileStages = (1U << CSfxPackagerDoc::PREFILE) |
		(1U << CSfxPackagerDoc::POSTFILE);
	constexpr unsigned InstallStages = FileStages |
		(1U << CSfxPackagerDoc::PREINSTALL) | (1U << CSfxPackagerDoc::POSTINSTALL);

	// Match the preambles in sfx/ProgressDlg.cpp. Insert references, not declarations.
	const ScriptVariable Variables[] =
	{
		{ _T("BASEPATH"), _T("Base install path"), InstallStages },
		{ _T("FILENAME"), _T("Current file name"), FileStages },
		{ _T("PATH"), _T("Current file's output directory"), FileStages },
		{ _T("FILEPATH"), _T("Current file's full output path"), FileStages },
		{ _T("CANCELLED"), _T("1 if cancelled; otherwise 0"), 1U << CSfxPackagerDoc::POSTINSTALL },
		{ _T("INSTALLOK"), _T("1 if installation succeeded; otherwise 0"), 1U << CSfxPackagerDoc::POSTINSTALL }
	};
}

BEGIN_MESSAGE_MAP(CScriptEditView, CDockablePane)
	ON_WM_CREATE()
	ON_WM_SIZE()
	ON_WM_SETFOCUS()
	ON_CBN_SELCHANGE(CID_SELECTOR, OnScriptSelected)
END_MESSAGE_MAP()

CScriptEditView::CScriptEditView()
{
	m_reScriptEditor.pane = this;
}

int CScriptEditView::OnCreate(LPCREATESTRUCT lpCreateStruct)
{
	if (CDockablePane::OnCreate(lpCreateStruct) == -1)
		return -1;

	CRect rect(0, 0, 0, 0);
	const DWORD style = WS_CHILD | WS_VISIBLE;
	ModifyStyleEx(0, WS_EX_CONTROLPARENT);
	if (!m_cbScriptSelect.Create(style | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, rect, this, CID_SELECTOR) ||
		!m_reScriptEditor.Create(this, rect, CID_EDITOR))
		return -1;

	m_cbScriptSelect.SetFont(&afxGlobalData.fontRegular);
	m_cbScriptSelect.AddString(_T("Initialization Script"));
	m_cbScriptSelect.AddString(_T("Pre-Install Script"));
	m_cbScriptSelect.AddString(_T("Pre-File Script"));
	m_cbScriptSelect.AddString(_T("Post-File Script"));
	m_cbScriptSelect.AddString(_T("Post-Install Script"));
	m_reScriptEditor.GetEdit().LimitText(1 << 20);
	RegisterIntrinsics();
	LoadSelectedScript();
	Layout();
	return 0;
}

void CScriptEditView::SetDocument(CSfxPackagerDoc *document)
{
	if (m_Document == document)
		return;

	UpdateDocWithActiveScript();
	m_Document = document;
	m_LastSel = document ? document->m_SelectedScriptStage : -1;
	if (m_LastSel < 0 || m_LastSel >= CSfxPackagerDoc::NUMTYPES)
		m_LastSel = document ? CSfxPackagerDoc::INITIALIZE : -1;
	LoadSelectedScript();
}

void CScriptEditView::DetachDocument(CSfxPackagerDoc *document)
{
	if (m_Document == document)
		SetDocument(nullptr);
}

void CScriptEditView::LoadSelectedScript()
{
	if (!m_reScriptEditor.GetSafeHwnd())
		return;

	m_Loading = true;
	m_cbScriptSelect.SetCurSel(m_LastSel);
	m_cbScriptSelect.EnableWindow(m_Document != nullptr);
	m_reScriptEditor.SetText(m_Document && m_LastSel >= 0 ?
		m_Document->m_Script[m_LastSel].GetString() : _T(""));
	m_reScriptEditor.SetReadOnly(m_Document == nullptr);
	m_reScriptEditor.EnableWindow(m_Document != nullptr);
	m_Loading = false;
}

void CScriptEditView::UpdateDocWithActiveScript()
{
	if (m_Loading || !m_Document || m_LastSel < 0 ||
		m_LastSel >= CSfxPackagerDoc::NUMTYPES || !m_reScriptEditor.GetSafeHwnd())
		return;

	CString text = m_reScriptEditor.GetText();
	// Rich Edit normalizes newlines; do not dirty an untouched project on a stage switch.
	CString stored = m_Document->m_Script[m_LastSel];
	stored.Replace(_T("\r\n"), _T("\n"));
	stored.Replace(_T("\r"), _T("\n"));
	stored.Replace(_T("\n"), _T("\r\n"));
	if (stored != text)
	{
		{
			std::lock_guard<std::mutex> lock(m_Document->m_ScriptMutex);
			m_Document->m_Script[m_LastSel] = text;
		}
		m_Document->SetModifiedFlag(TRUE);
	}
}

void CScriptEditView::OnScriptSelected()
{
	const int selected = m_cbScriptSelect.GetCurSel();
	if (!m_Document || selected < 0 || selected >= CSfxPackagerDoc::NUMTYPES || selected == m_LastSel)
		return;

	UpdateDocWithActiveScript();
	m_LastSel = selected;
	m_Document->m_SelectedScriptStage = selected;
	LoadSelectedScript();
	m_reScriptEditor.SetFocus();
}

void CScriptEditView::OnSize(UINT nType, int cx, int cy)
{
	CDockablePane::OnSize(nType, cx, cy);
	Layout();
}

void CScriptEditView::Layout()
{
	if (!m_cbScriptSelect.GetSafeHwnd() || !m_reScriptEditor.GetSafeHwnd())
		return;

	CRect rect;
	GetClientRect(rect);

	CRect cbr;
	m_cbScriptSelect.GetClientRect(cbr);

	CClientDC dc(this);

	// A combo's window height includes its drop-down list.
	m_cbScriptSelect.MoveWindow(0, 0, std::max<int>(0, rect.Width()), cbr.Height());
	m_reScriptEditor.MoveWindow(0, cbr.Height(), rect.Width(), std::max<int>(0, rect.Height() - cbr.Height()));
}

void CScriptEditView::OnSetFocus(CWnd *oldWindow)
{
	CDockablePane::OnSetFocus(oldWindow);
	if (m_Document && m_reScriptEditor.GetSafeHwnd())
		m_reScriptEditor.SetFocus();
}

BOOL CScriptEditView::HandleEditorNavigation(MSG *message)
{
	if (message->message == WM_KEYDOWN && message->wParam == VK_TAB)
	{
		CWnd *focus = GetFocus();
		if (focus == &m_cbScriptSelect)
		{
			m_reScriptEditor.SetFocus();
			return TRUE;
		}
		if ((GetKeyState(VK_SHIFT) & 0x8000) &&
			message->hwnd == m_reScriptEditor.GetEdit().GetSafeHwnd())
		{
			m_cbScriptSelect.SetFocus();
			return TRUE;
		}
	}

	return FALSE;
}

void CScriptEditView::ScriptEditor::OnTextChanged()
{
	pane->UpdateDocWithActiveScript();
}

void CScriptEditView::ScriptEditor::BuildContextMenu(CMenu &menu)
{
	CMenu variables;
	if (!variables.CreatePopupMenu())
		return;

	const unsigned stage = pane->m_Document && pane->m_LastSel >= 0 ? 1U << pane->m_LastSel : 0;
	const bool writable = pane->m_Document && !(GetEdit().GetStyle() & ES_READONLY);
	for (UINT i = 0; i < _countof(Variables); i++)
	{
		if (!(Variables[i].stages & stage))
			continue;

		CString label;
		label.Format(_T("%s - %s"), Variables[i].name, Variables[i].description);
		variables.AppendMenu(MF_STRING | (writable ? MF_ENABLED : MF_GRAYED), ContextMenuCommandFirst + i, label);
	}
	if (variables.GetMenuItemCount() == 0)
		variables.AppendMenu(MF_STRING | MF_GRAYED, ContextMenuCommandLast,
			_T("No implicit variables in this stage"));

	menu.AppendMenu(MF_SEPARATOR);
	if (menu.AppendMenu(MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(variables.GetSafeHmenu()),
		_T("Insert &variable")))
		variables.Detach(); // The parent popup now owns and destroys this submenu.
}

bool CScriptEditView::ScriptEditor::HandleContextMenuCommand(UINT command)
{
	if (command < ContextMenuCommandFirst || command >= ContextMenuCommandFirst + _countof(Variables))
		return false;

	const UINT index = command - ContextMenuCommandFirst;
	if (pane->m_Document && pane->m_LastSel >= 0 &&
		(Variables[index].stages & (1U << pane->m_LastSel)) && !(GetEdit().GetStyle() & ES_READONLY))
	{
		GetEdit().SetFocus();
		GetEdit().ReplaceSel(Variables[index].name, TRUE);
	}
	return true;
}

void CScriptEditView::RegisterIntrinsics()
{
	// Parameter metadata: name:type[modifier](description)=default.
	// Modifiers are label=value|... choices, inclusive numeric min..max,
	// or a filename filter (MFC description|pattern|...||).
	// Defaults initialize the wizard only; every argument is always emitted.
	// Quoted string values can include commas, delimiters and escaped characters.
	m_reScriptEditor.RegisterIntrinsic(_T("AbortInstall"), _T(""), _T("Immediately terminates the installer."));
	m_reScriptEditor.RegisterIntrinsic(_T("Array.contains"),
		_T("obj:expression(Value to compare with the elements of the array; any script value.)"), _T("Tests whether the array contains a matching value."));
	m_reScriptEditor.RegisterIntrinsic(_T("Array.join"),
		_T("separator:string(Text inserted between successive array elements; use an empty string to concatenate.)=','"), _T("Joins array elements into a string with a separator."));
	m_reScriptEditor.RegisterIntrinsic(_T("Array.remove"),
		_T("obj:expression(Value to match against array elements for removal.)"), _T("Removes matching array values and renumbers indices."));
	m_reScriptEditor.RegisterIntrinsic(_T("charToInt"),
		_T("ch:string(Text whose first character is converted to a numeric character code; empty text returns 0.)"), _T("Returns the first character's numeric code, or 0 for an empty string."));
	m_reScriptEditor.RegisterIntrinsic(_T("CompareStrings"),
		_T("str1:string(First string in the case-sensitive comparison.), "
		   "str2:string(Second string in the case-sensitive comparison.)"), _T("Compares strings case-sensitively; returns negative, zero, or positive."));
	m_reScriptEditor.RegisterIntrinsic(_T("CopyFile"),
		_T("src:filename(Path of the existing source file. Environment and registry references are expanded.), "
		   "dst:filename(Destination file path, including the new filename; an existing file is overwritten.)"), _T("Copies a file, overwriting an existing destination."));
	m_reScriptEditor.RegisterIntrinsic(_T("CreateDirectoryTree"),
		_T("path:directory(Directory path to create, including all missing parent directories.)"), _T("Creates a directory and any missing parent directories."));
	m_reScriptEditor.RegisterIntrinsic(_T("CreateShortcut"),
		_T("file:filename[Shortcuts (*.lnk)|*.lnk|All files (*.*)|*.*||](Path of the shortcut to create, normally ending in .lnk; missing parent directories are created.), "
		   "target:filename[Programs and scripts (*.exe;*.com;*.bat;*.cmd)|*.exe;*.com;*.bat;*.cmd|All files (*.*)|*.*||](Path of the executable or file the shortcut opens.), "
		   "args:string(Command-line arguments passed to the target; empty for no arguments.)='', "
		   "rundir:directory(Working directory used when running the target.)='', "
		   "desc:string(Description or tooltip text stored in the shortcut; empty to omit.)='', "
		   "showmode:int[Default=0|Normal=1|Maximized=3|Minimized (no activation)=7](Window mode: 0 leaves the default, 1 normal, 3 maximized, 7 minimized without activation.)=1, "
		   "icon:filename[Icon resources (*.ico;*.exe;*.dll)|*.ico;*.exe;*.dll|All files (*.*)|*.*||](Path to an executable, DLL, or .ico file containing the icon; empty for the default icon.)='', "
		   "iconidx:int(Zero-based icon index within the icon file; negative skips setting the icon.)=0"), _T("Creates a Windows shortcut with the specified launch settings."));
	m_reScriptEditor.RegisterIntrinsic(_T("CreateSymbolicLink"),
		_T("linkname:string(Path at which to create the symbolic link, not the target.), "
		   "targetname:string(Path of the file or directory the link points to; an existing directory selects directory-link mode.)"), _T("Creates a symbolic link to a file or directory."));
	m_reScriptEditor.RegisterIntrinsic(_T("CreateUninstallShortcut"),
		_T("folder:directory(Start Menu program group relative to the current user or all users Programs folder, or an absolute directory path. The shortcut will be named Uninstall.lnk.)"),
		_T("Creates a shortcut to this installation's registered uninstaller. Requires Include Uninstaller; returns 1 on success or 0 otherwise."));
	m_reScriptEditor.RegisterIntrinsic(_T("DeleteDirectory"),
		_T("path:directory(Directory to delete recursively, including its files and subdirectories.)"), _T("Recursively deletes a directory and its contents."));
	m_reScriptEditor.RegisterIntrinsic(_T("DeleteFile"),
		_T("path:filename(Path to a file or wildcard pattern (* or ?); matching files are deleted without recursion.)"), _T("Deletes a file or wildcard-matched files without recursion."));
	m_reScriptEditor.RegisterIntrinsic(_T("DeleteRegistryKey"),
		_T("root:string[Current user='HKEY_CURRENT_USER'|Local machine='HKEY_LOCAL_MACHINE'|"
		   "Current configuration='HKEY_CURRENT_CONFIG'](Registry hive: HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER, or HKEY_CURRENT_CONFIG (full name).)='HKEY_CURRENT_USER', "
		   "key:string(Path of the parent key relative to the selected hive.), "
		   "subkey:string(Subkey to delete, relative to the parent key. It must not contain subkeys.)"), _T("Deletes a registry subkey under the specified root and key."));
	m_reScriptEditor.RegisterIntrinsic(_T("DownloadFile"),
		_T("url:string(URL of the file to download; passed directly to the HTTP downloader.), "
		   "file:filename(Local destination file path; passed directly to the downloader.)"), _T("Downloads a URL to a local file."));
	m_reScriptEditor.RegisterIntrinsic(_T("Echo"),
		_T("msg:string(Text sent to installer output. Environment and registry references are expanded.)"), _T("Writes a message to installer output, expanding environment and registry references."));
	m_reScriptEditor.RegisterIntrinsic(_T("eval"),
		_T("jsCode:string(TinyJS source text containing the expression to evaluate; its value is returned.)"), _T("Evaluates an expression and returns its result."));
	m_reScriptEditor.RegisterIntrinsic(_T("exec"),
		_T("jsCode:string(TinyJS source text containing the statements to execute.)"), _T("Executes script code."));
	m_reScriptEditor.RegisterIntrinsic(_T("FileExists"),
		_T("path:string(File or directory path to test. Environment and registry references are expanded.)"), _T("Tests whether a file or directory exists."));
	m_reScriptEditor.RegisterIntrinsic(_T("FilenameHasExtension"),
		_T("filename:filename(Filename or path whose extension is checked.), "
		   "ext:string(Expected extension without a leading dot (e.g. exe); comparison ignores case.)"), _T("Tests an extension case-insensitively; ext excludes the leading dot."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetCurrentDateString"), _T(""), _T("Returns the local date as YYYY/MM/DD."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetFileNameFromPath"),
		_T("filepath:filename(Path containing a slash or backslash before the filename to extract.)"), _T("Returns the filename following the final path separator."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetGlobalEnvironmentVariable"),
		_T("varname:string(Name of the environment variable to read from the current process.)"), _T("Reads an environment variable from the current process."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetGlobalInt"),
		_T("name:string(Name used with SetGlobalInt; an unknown name returns 0.)"), _T("Returns a named installer integer, or 0 if absent."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetExeVersion"),
		_T("file:filename[Executables and libraries (*.exe;*.dll;*.ocx)|*.exe;*.dll;*.ocx|All files (*.*)|*.*||](Path to the executable or other file containing a version resource.)"), _T("Returns the file version as major.minor.build.revision."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetLicenseKey"), _T(""), _T("Returns the license key entered in the license dialog."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetLicenseOrg"), _T(""), _T("Returns the organization entered in the license dialog."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetLicenseUser"), _T(""), _T("Returns the user name entered in the license dialog."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetProperty"),
		_T("name:string(Name of the installer property to retrieve, as used by SetProperty.)"), _T("Returns a named installer property's value."));
	m_reScriptEditor.RegisterIntrinsic(_T("GetRegistryKeyValue"),
		_T("root:string[Current user='HKEY_CURRENT_USER'|Local machine='HKEY_LOCAL_MACHINE'|"
		   "Current configuration='HKEY_CURRENT_CONFIG'](Registry hive: HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER, or HKEY_CURRENT_CONFIG (full name).)='HKEY_CURRENT_USER', "
		   "key:string(Key path relative to the selected hive. Forward slashes are also accepted.), "
		   "name:string(Registry value name; an empty string requests the default value.)"), _T("Reads a registry string, DWORD, or QWORD value."));
	m_reScriptEditor.RegisterIntrinsic(_T("Integer.parseInt"),
		_T("str:string(Text representing an integer; base is inferred (decimal, leading 0 for octal, 0x for hex).)"), _T("Parses an integer with automatic base detection."));
	m_reScriptEditor.RegisterIntrinsic(_T("Integer.valueOf"),
		_T("str:string(A single character whose numeric code is returned; any other length returns 0.)"), _T("Returns a single character's numeric code, otherwise 0."));
	m_reScriptEditor.RegisterIntrinsic(_T("IsDirectory"),
		_T("path:directory(Path to test for an existing directory.)"), _T("Tests whether a path identifies a directory."));
	m_reScriptEditor.RegisterIntrinsic(_T("IsDirectoryEmpty"),
		_T("path:directory(Directory path to test for emptiness.)"), _T("Tests whether a directory is empty."));
	m_reScriptEditor.RegisterIntrinsic(_T("JSON.stringify"),
		_T("obj:expression(Script value to serialize as JSON; may be a scalar, object, or array.), "
		   "replacer:expression(Unused by this TinyJS implementation; pass null.)=null"), _T("Serializes a value to JSON; replacer is ignored."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.abs"),
		_T("a:float(Number whose absolute magnitude is returned.)"), _T("Returns the absolute value."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.acos"),
		_T("a:float[-1..1](Cosine value in the range -1 to 1; result is an angle in radians.)"), _T("Returns the inverse cosine in radians."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.acosh"),
		_T("a:float[1..](Hyperbolic cosine value of at least 1.)=1"), _T("Returns the inverse hyperbolic cosine."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.asin"),
		_T("a:float[-1..1](Sine value in the range -1 to 1; result is an angle in radians.)"), _T("Returns the inverse sine in radians."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.asinh"),
		_T("a:float(Hyperbolic sine value; any real number.)"), _T("Returns the inverse hyperbolic sine."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.atan"),
		_T("a:float(Tangent value; result is an angle in radians.)"), _T("Returns the inverse tangent in radians."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.atanh"),
		_T("a:float(Input value. Intended domain is -1 < a < 1; this revision actually calls atan.)"), _T("Intended as inverse hyperbolic tangent; currently computes atan."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.cos"),
		_T("a:float(Angle in radians. Use Math.toRadians to convert degrees.)"), _T("Returns the cosine of an angle in radians."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.cosh"),
		_T("a:float(Real-valued argument to the hyperbolic cosine.)"), _T("Returns the hyperbolic cosine."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.E"), _T(""), _T("Returns Euler's number e."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.exp"),
		_T("a:float(Exponent to which the constant e is raised.)"), _T("Returns e raised to the power a."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.log"),
		_T("a:float(Positive number whose natural logarithm (base e) is returned.)=1"), _T("Returns the natural logarithm."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.log10"),
		_T("a:float(Positive number whose base-10 logarithm is returned.)=1"), _T("Returns the base-10 logarithm."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.min"),
		_T("a:float(First numeric value to compare.), "
		   "b:float(Second numeric value to compare; the smaller of the two is returned.)"), _T("Returns the smaller value."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.max"),
		_T("a:float(First numeric value to compare.), "
		   "b:float(Second numeric value to compare; the larger of the two is returned.)"), _T("Returns the larger value."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.PI"), _T(""), _T("Returns pi."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.pow"),
		_T("a:float(Base number to be raised to a power.), "
		   "b:float(Exponent to raise the base to.)"), _T("Returns a raised to the power b."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.range"),
		_T("x:float(Value to clamp to the allowed range.), "
		   "a:float(Lower limit of the range; must be no greater than b.), "
		   "b:float(Upper limit of the range; must be no less than a.)"), _T("Clamps x between a and b."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.rand"), _T(""), _T("Returns a random number from 0 to 1 inclusive."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.randInt"),
		_T("min:int(Inclusive integer lower bound; must be no greater than max.), "
		   "max:int(Inclusive integer upper bound; must be no less than min.)"), _T("Returns a random integer between min and max inclusive."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.round"),
		_T("a:float(Number to round to the nearest integer; halfway cases round away from zero.)"), _T("Rounds to the nearest integer, with ties away from zero."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.sign"),
		_T("a:float(Number to test; negative gives -1, zero gives 0, positive gives 1.)"), _T("Returns -1, 0, or 1 according to the value's sign."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.sin"),
		_T("a:float(Angle in radians. Use Math.toRadians to convert degrees.)"), _T("Returns the sine of an angle in radians."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.sinh"),
		_T("a:float(Real-valued argument to the hyperbolic sine.)"), _T("Returns the hyperbolic sine."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.sqr"),
		_T("a:float(Number to square (multiply by itself).)"), _T("Returns the square of a."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.sqrt"),
		_T("a:float[0..](Nonnegative number whose square root is returned.)"), _T("Returns the square root of a."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.tan"),
		_T("a:float(Angle in radians; avoid odd multiples of pi/2 where tangent is undefined.)"), _T("Returns the tangent of an angle in radians."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.tanh"),
		_T("a:float(Real-valued argument to the hyperbolic tangent.)"), _T("Returns the hyperbolic tangent."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.toDegrees"),
		_T("a:float(Angle in radians to convert to degrees.)"), _T("Converts radians to degrees."));
	m_reScriptEditor.RegisterIntrinsic(_T("Math.toRadians"),
		_T("a:float(Angle in degrees to convert to radians.)"), _T("Converts degrees to radians."));
	m_reScriptEditor.RegisterIntrinsic(_T("MessageBox"),
		_T("title:string(Text shown in the dialog title bar.), "
		   "msg:string(Message text shown in the body of the dialog.)"), _T("Displays a message box with an OK button."));
	m_reScriptEditor.RegisterIntrinsic(_T("MessageBoxYesNo"),
		_T("title:string(Text shown in the confirmation dialog title bar.), "
		   "msg:string(Question or message shown above the Yes and No buttons.)"), _T("Displays a Yes/No prompt; returns 1 for Yes, otherwise 0."));
	m_reScriptEditor.RegisterIntrinsic(_T("Object.dump"), _T(""), _T("Prints the object's contents."));
	m_reScriptEditor.RegisterIntrinsic(_T("Object.clone"), _T(""), _T("Returns a copy of the object."));
	m_reScriptEditor.RegisterIntrinsic(_T("RegistryKeyValueExists"),
		_T("root:string[Current user='HKEY_CURRENT_USER'|Local machine='HKEY_LOCAL_MACHINE'|"
		   "Current configuration='HKEY_CURRENT_CONFIG'](Registry hive: HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER, or HKEY_CURRENT_CONFIG (full name).)='HKEY_CURRENT_USER', "
		   "key:string(Key path relative to the selected hive. Forward slashes are also accepted.), "
		   "name:string(Nonempty registry value name to check; this implementation does not test the unnamed default.)"), _T("Tests whether a named registry value exists."));
	m_reScriptEditor.RegisterIntrinsic(_T("RenameFile"),
		_T("filename:filename(Existing file path to rename or move.), "
		   "newname:filename(New full file path, including the destination name.)"), _T("Renames or moves a file."));
	m_reScriptEditor.RegisterIntrinsic(_T("SetGlobalEnvironmentVariable"),
		_T("varname:string(Name of the machine-wide environment variable to write.), "
		   "val:string(New string value to store; environment and registry references are expanded first.)"), _T("Writes a machine-wide environment variable to the registry."));
	m_reScriptEditor.RegisterIntrinsic(_T("SetGlobalInt"),
		_T("name:string(Name used to store and later retrieve the installer-wide integer.), "
		   "val:int(Integer value to store under that name.)"), _T("Stores a named installer integer."));
	m_reScriptEditor.RegisterIntrinsic(_T("SetProperty"),
		_T("name:string(Installer property name to create or update.), "
		   "type:string[String='string'|Integer='int'|Float='float'|GUID='guid'|Enumeration='enum'|Boolean='bool'](Data type: string, int, float, guid, enum, or bool; unrecognized types remain strings.)='string', "
		   "aspect:string[Unchanged=''|Filename='filename'|Directory='directory'|RGB='rgb'|RGBA='rgba'|On/Off='onoff'|Yes/No='yesno'|True/False='truefalse'|"
		   "Enabled/Disabled='abled'|Font='font'|Date='date'|Time='time'|"
		   "IP address='ipaddr'](Display aspect (filename, directory, rgb, rgba, onoff, yesno, truefalse, abled, font, date, time, ipaddr); empty skips setting it.)='', "
		   "value:string(Initial or replacement value as text, converted to the requested property type.)"), _T("Creates or updates an installer property with a type and display aspect."));
	m_reScriptEditor.RegisterIntrinsic(_T("SetRegistryKeyValue"),
		_T("root:string[Current user='HKEY_CURRENT_USER'|Local machine='HKEY_LOCAL_MACHINE'|"
		   "Current configuration='HKEY_CURRENT_CONFIG'](Registry hive: HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER, or HKEY_CURRENT_CONFIG (full name).)='HKEY_CURRENT_USER', "
		   "key:string(Key path relative to the selected hive. Forward slashes are also accepted.), "
		   "name:string(Name of the registry string value to write; empty selects the default value.), "
		   "val:string(String data to write as REG_SZ; environment and registry references are expanded first.)"), _T("Writes a registry string value, creating the key if needed."));
	m_reScriptEditor.RegisterIntrinsic(_T("ShowLicenseAcceptanceDlg"), _T(""), _T("Displays license acceptance; cancelling terminates the installer."));
	m_reScriptEditor.RegisterIntrinsic(_T("ShowLicenseDlg"), _T(""), _T("Displays license entry; cancelling terminates the installer."));
	m_reScriptEditor.RegisterIntrinsic(_T("SpawnProcess"),
		_T("cmd:filename[Programs and scripts (*.exe;*.com;*.bat;*.cmd)|*.exe;*.com;*.bat;*.cmd|All files (*.*)|*.*||](Executable or file path to launch using the Windows runas (elevated) verb.), "
		   "params:string(Command-line arguments for the process; do not include the executable path.)='', "
		   "rundir:directory(Working directory of the new process; empty uses the default.)='', "
		   "block:bool(True waits for the process to exit; false lets the script continue immediately.)=true"), _T("Launches a process with elevation, optionally waiting for it to exit."));
	m_reScriptEditor.RegisterIntrinsic(_T("String.charAt"),
		_T("pos:int(Zero-based character index in the string; out-of-range indices return empty text.)"), _T("Returns the character at the zero-based position."));
	m_reScriptEditor.RegisterIntrinsic(_T("String.charCodeAt"),
		_T("pos:int(Zero-based character index whose numeric code is returned; out of range returns 0.)"), _T("Returns the character code at the zero-based position."));
	m_reScriptEditor.RegisterIntrinsic(_T("String.fromCharCode"),
		_T("char:int(Numeric TCHAR character code to convert to a one-character string.)"), _T("Creates a string from a character code."));
	m_reScriptEditor.RegisterIntrinsic(_T("String.includes"),
		_T("str:string(Substring to search for in the string.), "
		   "sensitive:bool(True makes the search case-sensitive; false ignores case.)=true"), _T("Tests for a substring with selectable case sensitivity."));
	m_reScriptEditor.RegisterIntrinsic(_T("String.indexOf"),
		_T("search:string(Substring to find; the search is case-sensitive and starts at the beginning.)"), _T("Returns the first matching position, or -1 if absent."));
	m_reScriptEditor.RegisterIntrinsic(_T("String.split"),
		_T("separator:string(Single-character separator used to split the string; this implementation advances one character per match.)=','"), _T("Splits the string into an array using a separator."));
	m_reScriptEditor.RegisterIntrinsic(_T("String.substring"),
		_T("lo:int[0..](Zero-based starting index, inclusive.)=0, "
		   "hi:int[0..](Zero-based ending index, exclusive; must be greater than lo and within the string length.)=1"), _T("Returns characters from lo through hi exclusive."));
	m_reScriptEditor.RegisterIntrinsic(_T("TextFileClose"),
		_T("handle:expression(Open handle returned by TextFileOpen; do not reuse it after closing.)"), _T("Closes an open text file."));
	m_reScriptEditor.RegisterIntrinsic(_T("TextFileOpen"),
		_T("filename:filename[Text and configuration files (*.txt;*.log;*.ini;*.cfg;*.csv)|*.txt;*.log;*.ini;*.cfg;*.csv|All files (*.*)|*.*||"
		   "](Path of the file to open; passed directly to the C runtime without reference expansion.), "
		   "mode:string[Read='r'|Write (truncate)='w'|Append='a'|Read/update='r+'|Write/update='w+'|Append/update='a+'|Read UTF-8='r, ccs=UTF-8'|"
		   "Write UTF-8='w, ccs=UTF-8'|Append UTF-8='a, ccs=UTF-8'](C fopen mode: r=read, w=write (truncate), a=append, + enables update; e.g. r, ccs=UTF-8.)='r, ccs=UTF-8'"), _T("Opens a text file using a C runtime mode string; returns a handle."));
	m_reScriptEditor.RegisterIntrinsic(_T("TextFileReachedEOF"),
		_T("handle:expression(Open handle returned by TextFileOpen; EOF is set after a read reaches the end.)"), _T("Tests whether end-of-file has been encountered."));
	m_reScriptEditor.RegisterIntrinsic(_T("TextFileReadLn"),
		_T("handle:expression(Open handle returned by TextFileOpen, opened for reading.)"), _T("Reads the next line from an open text file."));
	m_reScriptEditor.RegisterIntrinsic(_T("TextFileWrite"),
		_T("handle:expression(Open handle returned by TextFileOpen, opened for writing or appending.), "
		   "text:string(Text to write; environment and registry references are expanded, and no newline is added automatically.)"), _T("Writes text, expanding environment and registry references."));
	m_reScriptEditor.RegisterIntrinsic(_T("ToLower"),
		_T("str:string(String to convert to lowercase.)"), _T("Returns the string converted to lowercase."));
	m_reScriptEditor.RegisterIntrinsic(_T("ToUpper"),
		_T("str:string(String to convert to uppercase.)"), _T("Returns the string converted to uppercase."));
	m_reScriptEditor.RegisterIntrinsic(_T("trace"), _T(""), _T("Prints the interpreter's root variables."));
}
